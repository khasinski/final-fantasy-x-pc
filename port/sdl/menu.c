/* The Escape menu in the window. The game stands still while it is open: menuRun is called between two vertical blanks and
 * returns when the player goes on. See "Escape menu" in docs/PLATFORM.md. */
#include "sdl.h"
#include "menu.h"
#include "update.h"
#include "update_install.h"
#include "ffx_features.h"
#include "ffx_debug_menus.h"
#include "../graphics/gs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_LINES = 1440, STICK = 16000, FIRST_REPEAT = 400, REPEAT = 90 };

Settings sdlSettings;
static char s_File[SETTINGS_PATH];       /* "": this run neither reads nor writes settings */
static Menu s_Menu;
static MenuImage s_Image;
static SDL_GPUTexture *s_Texture, *s_Label;
static int s_TextureWidth, s_TextureHeight;
static int s_Painted;

/* ---- the file ---- */

void sdlFeaturesSync(void)
{
    ffxFeatures.cutsceneSkip = sdlSettings.cutsceneSkip;
    ffxFeatures.encounters = sdlSettings.encounters;
    ffxFeatures.sharedAp = sdlSettings.sharedAp;
    ffxFeatures.alwaysSensor = sdlSettings.alwaysSensor;
    ffxFeatures.autosave = sdlSettings.autosave;
    ffxFeatures.pal60 = sdlSettings.pal60;
    ffxFeatures.fastSphereGrid = sdlSettings.fastSphereGrid;
    ffxFeatures.lightningHud = sdlSettings.lightningHud;
    ffxFeatures.capture10x = sdlSettings.capture10x;
    ffxFeatures.boostDrops = sdlSettings.boostDrops;
    ffxFeatures.luluOverdriveFix = sdlSettings.luluOverdriveFix;
    ffxFeatures.forceHighPoly = sdlSettings.forceHighPoly;
    ffxFeatures.weddingYuna = sdlSettings.weddingYuna;
    ffxFeatures.fieldYuna = sdlSettings.fieldYuna;
    ffxFeatures.autoBattle = sdlSettings.autoBattle;
    ffxFeatures.bugfixes = sdlSettings.bugfixes;
    ffxFeatures.fixBlastPunch = sdlSettings.fixBlastPunch;
    ffxFeatures.fixDeltaAttack = sdlSettings.fixDeltaAttack;
    ffxFeatures.fixOpuVran = sdlSettings.fixOpuVran;
    ffxFeatures.fixMoviePack = sdlSettings.fixMoviePack;
    ffxFeatures.fixUnderwaterSfx = sdlSettings.fixUnderwaterSfx;
    ffxFeatures.fixMiscBugs = sdlSettings.fixMiscBugs;
    ffxFeatures.fixWidescreenChr = sdlSettings.fixWidescreenChr;
    ffxFeatures.fixFpuClamp = sdlSettings.fixFpuClamp;
    ffxFeatures.fixAuronPonytail = sdlSettings.fixAuronPonytail;
    ffxFeatures.fixHiddenWeapon = sdlSettings.fixHiddenWeapon;
    ffxFeatures.fixSeymourWedding = sdlSettings.fixSeymourWedding;
    ffxFeatures.fixKimahriPoint = sdlSettings.fixKimahriPoint;
    ffxFeatures.fixKimahriHair = sdlSettings.fixKimahriHair;
    ffxDebugFlags.engineDebug = sdlSettings.dbgEngineDebug;
    ffxDebugFlags.effectDebug = sdlSettings.dbgEffectDebug;
    ffxDebugFlags.menuDebugHud = sdlSettings.dbgMenuDebugHud;
    ffxDebugFlags.blitzCheats = sdlSettings.dbgBlitzCheats;
    ffxDebugFlags.invincible = sdlSettings.dbgInvincible;
    ffxDebugFlags.freeMp = sdlSettings.dbgFreeMp;
    ffxDebugFlags.alwaysCrit = sdlSettings.dbgAlwaysCrit;
    ffxDebugFlags.fixedDamage = sdlSettings.dbgFixedDamage;
    ffxDebugFlags.apGil100x = sdlSettings.dbgApGil100x;
    ffxDebugFlags.rareSteal = sdlSettings.dbgRareSteal;
    ffxDebugFlags.firstStrike = sdlSettings.dbgFirstStrike;
    if (!ffxFeatures.cutsceneSkip) {
        ffxCutsceneSkipStop();
    }
}

void sdlSettingsStart(int interactive)
{
    const char *path = getenv("FFX_CONFIG");
    static char card[SETTINGS_PATH];
    char *folder = 0;

    sdlSettings = settingsDefaults;
    if (interactive) {
        folder = SDL_GetPrefPath(0, "ffx-pc");
    }
    if (path) {
        SDL_strlcpy(s_File, path, sizeof(s_File));
    } else if (folder) {
        snprintf(s_File, sizeof(s_File), "%ssettings.ini", folder);
    }
    if (*s_File) {
        ffxLog("settings: %s%s", s_File, settingsLoad(&sdlSettings, s_File) == 0 ? "" : " (new)");
    }
    if (folder && !ffxOptions.card) {
        snprintf(card, sizeof(card), "%scard", folder);
        ffxOptions.card = card;
        ffxLog("memory card: %s", card);
    }
    SDL_free(folder);
    /* the command line decides for this run */
    if (ffxOptions.fullscreen) {
        sdlSettings.fullscreen = 1;
    }
    if (ffxOptions.aspect) {
        sdlSettings.aspect = ffxOptions.aspect;
    }
    ffxOptions.aspect = sdlSettings.aspect;
    if (ffxOptions.scale) {
        sdlSettings.resolution = ffxOptions.scale - 1;
    }
    ffxOptions.scale = sdlSettings.resolution + 1;
    if (ffxOptions.sharpen) {
        sdlSettings.sharpen = ffxOptions.sharpen;
    }
    ffxOptions.sharpen = sdlSettings.sharpen;
    if (ffxOptions.bloom) {
        sdlSettings.bloom = ffxOptions.bloom;
    }
    ffxOptions.bloom = sdlSettings.bloom;
    if (ffxOptions.colorGrade) {
        sdlSettings.colorGrade = ffxOptions.colorGrade;
    }
    ffxOptions.colorGrade = sdlSettings.colorGrade;
    if (ffxOptions.crt) {
        sdlSettings.crt = ffxOptions.crt;
    }
    ffxOptions.crt = sdlSettings.crt;
    if (ffxOptions.aniso) {
        sdlSettings.aniso = ffxOptions.aniso;
    }
    ffxOptions.aniso = sdlSettings.aniso;
    if (ffxOptions.aa) {
        sdlSettings.aa = ffxOptions.aa;
    }
    ffxOptions.aa = sdlSettings.aa;
    if (ffxOptions.smoothPacing) {
        sdlSettings.smoothPacing = ffxOptions.smoothPacing;
    }
    ffxOptions.smoothPacing = sdlSettings.smoothPacing;
    if (ffxOptions.cameraSmooth) {
        sdlSettings.cameraSmooth = ffxOptions.cameraSmooth;
    }
    ffxOptions.cameraSmooth = sdlSettings.cameraSmooth;
    if (ffxOptions.fpsCap) {
        sdlSettings.fpsCap = ffxOptions.fpsCap;
    }
    ffxOptions.fpsCap = sdlSettings.fpsCap;
    if (ffxOptions.interpolate) {
        sdlSettings.interpolate = ffxOptions.interpolate;
    }
    ffxOptions.interpolate = sdlSettings.interpolate;
    if (ffxOptions.renderer) {
        sdlSettings.software = !strcmp(ffxOptions.renderer, "soft") ? 1 : !strcmp(ffxOptions.renderer, "hw") ? 2 : 0;
    } else if (ffxOptions.window) {
        ffxOptions.renderer = sdlSettings.software == 1 ? "soft" : sdlSettings.software == 2 ? "hw" : "gs";
    }
    if (ffxCliFeatureMask & FFX_CLI_CUTSCENE_SKIP) {
        sdlSettings.cutsceneSkip = ffxFeatures.cutsceneSkip;
    }
    if (ffxCliFeatureMask & FFX_CLI_ENCOUNTERS) {
        sdlSettings.encounters = ffxFeatures.encounters;
    }
    if (ffxCliFeatureMask & FFX_CLI_SHARED_AP) {
        sdlSettings.sharedAp = ffxFeatures.sharedAp;
    }
    if (ffxCliFeatureMask & FFX_CLI_ALWAYS_SENSOR) {
        sdlSettings.alwaysSensor = ffxFeatures.alwaysSensor;
    }
    if (ffxCliFeatureMask & FFX_CLI_AUTOSAVE) {
        sdlSettings.autosave = ffxFeatures.autosave;
    }
    if (ffxCliFeatureMask & FFX_CLI_PAL60) {
        sdlSettings.pal60 = ffxFeatures.pal60;
    }
    if (ffxCliFeatureMask & FFX_CLI_FAST_SPHERE) {
        sdlSettings.fastSphereGrid = ffxFeatures.fastSphereGrid;
    }
    if (ffxCliFeatureMask & FFX_CLI_LIGHTNING_HUD) {
        sdlSettings.lightningHud = ffxFeatures.lightningHud;
    }
    if (ffxCliFeatureMask & FFX_CLI_CAPTURE_10X) {
        sdlSettings.capture10x = ffxFeatures.capture10x;
    }
    if (ffxCliFeatureMask & FFX_CLI_BOOST_DROPS) {
        sdlSettings.boostDrops = ffxFeatures.boostDrops;
    }
    if (ffxCliFeatureMask & FFX_CLI_LULU_OVERDRIVE) {
        sdlSettings.luluOverdriveFix = ffxFeatures.luluOverdriveFix;
    }
    if (ffxCliFeatureMask & FFX_CLI_HIGH_POLY) {
        sdlSettings.forceHighPoly = ffxFeatures.forceHighPoly;
    }
    if (ffxCliFeatureMask & FFX_CLI_WEDDING_YUNA) {
        sdlSettings.weddingYuna = ffxFeatures.weddingYuna;
    }
    if (ffxCliFeatureMask & FFX_CLI_FIELD_YUNA) {
        sdlSettings.fieldYuna = ffxFeatures.fieldYuna;
    }
    if (ffxCliFeatureMask & FFX_CLI_AUTO_BATTLE) {
        sdlSettings.autoBattle = ffxFeatures.autoBattle;
    }
    if (ffxCliFeatureMask & FFX_CLI_BUGFIXES) {
        sdlSettings.bugfixes = ffxFeatures.bugfixes;
        sdlSettings.fixBlastPunch = ffxFeatures.fixBlastPunch;
        sdlSettings.fixDeltaAttack = ffxFeatures.fixDeltaAttack;
        sdlSettings.fixOpuVran = ffxFeatures.fixOpuVran;
        sdlSettings.fixMoviePack = ffxFeatures.fixMoviePack;
        sdlSettings.fixUnderwaterSfx = ffxFeatures.fixUnderwaterSfx;
        sdlSettings.fixMiscBugs = ffxFeatures.fixMiscBugs;
        sdlSettings.fixWidescreenChr = ffxFeatures.fixWidescreenChr;
        sdlSettings.fixFpuClamp = ffxFeatures.fixFpuClamp;
        sdlSettings.fixAuronPonytail = ffxFeatures.fixAuronPonytail;
        sdlSettings.fixHiddenWeapon = ffxFeatures.fixHiddenWeapon;
        sdlSettings.fixSeymourWedding = ffxFeatures.fixSeymourWedding;
        sdlSettings.fixKimahriPoint = ffxFeatures.fixKimahriPoint;
        sdlSettings.fixKimahriHair = ffxFeatures.fixKimahriHair;
    }
    if (ffxCliFeatureMask & FFX_CLI_FIX_WIDESCREEN_CHR) {
        sdlSettings.fixWidescreenChr = ffxFeatures.fixWidescreenChr;
    }
    if (ffxCliFeatureMask & FFX_CLI_FIX_FPU) {
        sdlSettings.fixFpuClamp = ffxFeatures.fixFpuClamp;
    }
    if (ffxDebugFlags.blitzCheats) {
        sdlSettings.dbgBlitzCheats = 1;
    }
    sdlFeaturesSync();
#ifndef FFX_VERSION
#define FFX_VERSION "dev"
#endif
    if (sdlSettings.checkUpdates && ffxOptions.window && ffxOptions.vsyncs == 0 &&
        ffxOptions.frames == 0 && !ffxOptions.padScript && !ffxOptions.probe && !ffxOptions.effects) {
        if (updateApplyCachedTag(FFX_VERSION, sdlSettings.lastUpdateTag, sizeof(sdlSettings.lastUpdateTag)) < 0) {
            sdlSettingsSave();
        }
        updateStartCheck(FFX_VERSION, sdlSettings.lastUpdateCheck, sdlSettings.lastUpdateTag);
    }
}

void sdlUpdatePoll(void)
{
    if (updatePollResult(&sdlSettings.lastUpdateCheck, sdlSettings.lastUpdateTag, sizeof(sdlSettings.lastUpdateTag))) {
        sdlSettingsSave();
    }
}

void sdlSettingsSave(void)
{
    if (*s_File && settingsSave(&sdlSettings, s_File) != 0) {
        ffxLog("cannot write %s", s_File);
    }
}

/* ---- the file dialog ---- */

static SDL_AtomicInt s_Answered;
static int s_Asking;
static char s_Answer[SETTINGS_PATH];

static void SDLCALL answer(void *unused, const char *const *files, int filter)
{
    (void)unused, (void)filter;
    *s_Answer = 0;
    if (files && *files) {
        SDL_strlcpy(s_Answer, *files, sizeof(s_Answer));
    }
    SDL_SetAtomicInt(&s_Answered, 1);      /* may be another thread */
}

static void ask(SDL_Window *window)
{
    static const SDL_DialogFileFilter filters[] = { { "Final Fantasy X disc image", "iso" }, { "All files", "*" } };

    if (!s_Asking) {
        s_Asking = 1;
        SDL_SetAtomicInt(&s_Answered, 0);
        SDL_ShowOpenFileDialog(answer, 0, window, filters, 2, 0, false);
    }
}

static const char *refused(int why)
{
    return why == 2 ? "This is not a supported Final Fantasy X disc." : "This file is not a disc image.";
}

const char *sdlAskDisc(void)
{
    int why;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return 0;
    }
    if (*sdlSettings.disc && ffxDiscCheck(sdlSettings.disc) == 0) {
        return sdlSettings.disc;
    }
    for (;;) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Final Fantasy X",
                                 "Choose the ISO image of your Final Fantasy X disc (PAL, USA, Japan, or International).", 0);
        ask(0);
        while (!SDL_GetAtomicInt(&s_Answered)) {
            SDL_PumpEvents();
            SDL_Delay(10);
        }
        s_Asking = 0;
        if (!*s_Answer) {
            return 0;
        }
        why = ffxDiscCheck(s_Answer);
        if (why == 0) {
            SDL_strlcpy(sdlSettings.disc, s_Answer, sizeof(sdlSettings.disc));
            sdlSettingsSave();
            return sdlSettings.disc;
        }
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Final Fantasy X", refused(why), 0);
    }
}

static void answered(void)
{
    int why;

    if (!s_Asking || !SDL_GetAtomicInt(&s_Answered)) {
        return;
    }
    s_Asking = 0;
    if (!*s_Answer) {
        return;
    }
    why = ffxDiscCheck(s_Answer);
    if (why) {
        menuStatus(&s_Menu, refused(why));
        return;
    }
    SDL_strlcpy(s_Menu.s.disc, s_Answer, sizeof(s_Menu.s.disc));
    s_Menu.changed = 1;
    menuStatus(&s_Menu, "The game uses this image from the next start.");
}

/* ---- pictures ---- */

static int upload(SDL_GPUCommandBuffer *commands, SDL_GPUTexture *texture, const MenuImage *image)
{
    SDL_GPUDevice *device = sdlDevice();
    SDL_GPUTransferBufferCreateInfo info = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = (Uint32)(image->width * image->height * 4) };
    SDL_GPUTransferBuffer *buffer = SDL_CreateGPUTransferBuffer(device, &info);
    SDL_GPUTextureTransferInfo from = { .transfer_buffer = buffer, .pixels_per_row = (Uint32)image->width, .rows_per_layer = (Uint32)image->height };
    SDL_GPUTextureRegion to = { .texture = texture, .w = (Uint32)image->width, .h = (Uint32)image->height, .d = 1 };
    SDL_GPUCopyPass *pass;
    void *map = buffer ? SDL_MapGPUTransferBuffer(device, buffer, false) : 0;

    if (map) {
        memcpy(map, image->pixels, info.size);
        SDL_UnmapGPUTransferBuffer(device, buffer);
        pass = SDL_BeginGPUCopyPass(commands);
        SDL_UploadToGPUTexture(pass, &from, &to, true);
        SDL_EndGPUCopyPass(pass);
    }
    SDL_ReleaseGPUTransferBuffer(device, buffer);
    return map != 0;
}

static SDL_GPUTexture *newTexture(int width, int height)
{
    SDL_GPUTextureCreateInfo info = {
        .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width = (Uint32)width, .height = (Uint32)height, .layer_count_or_depth = 1, .num_levels = 1,
    };

    return SDL_CreateGPUTexture(sdlDevice(), &info);
}

static void show(SDL_Window *window)
{
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(sdlDevice());
    SDL_GPUTexture *screen = 0;
    SDL_GPUBlitInfo blit = { .load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_LINEAR };
    Uint32 w = 0, h = 0;
    int width, height;

    if (!commands) {
        return;
    }
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(commands, window, &screen, &w, &h) || !screen || !w || !h) {
        SDL_SubmitGPUCommandBuffer(commands);
        SDL_Delay(10);      /* minimized */
        return;
    }
    /* on very large screens the picture is enlarged a little; painting it takes the processor's time */
    height = h > MOST_LINES ? MOST_LINES : (int)h;
    width = (int)((float)w * (float)height / (float)h);
    if (s_Menu.dirty || width != s_Image.width || height != s_Image.height) {
        if (menuImageSize(&s_Image, width, height) != 0) {
            ffxFatal("no memory for the menu");
        }
        menuPaint(&s_Image, &s_Menu);
        s_Menu.dirty = 0;
        s_Painted = 1;
    }
    if (width != s_TextureWidth || height != s_TextureHeight) {
        SDL_ReleaseGPUTexture(sdlDevice(), s_Texture);
        s_Texture = newTexture(width, height);
        s_TextureWidth = width;
        s_TextureHeight = height;
        s_Painted = 1;
    }
    if (!s_Texture) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    if (s_Painted && upload(commands, s_Texture, &s_Image)) {
        s_Painted = 0;
    }
    blit.source.texture = s_Texture;
    blit.source.w = (Uint32)width;
    blit.source.h = (Uint32)height;
    blit.destination.texture = screen;
    blit.destination.w = w;
    blit.destination.h = h;
    SDL_BlitGPUTexture(commands, &blit);
    SDL_SubmitGPUCommandBuffer(commands);
}

void sdlShowRate(SDL_GPUCommandBuffer *commands, SDL_GPUTexture *screen, Uint32 w, Uint32 h)
{
    static MenuImage image;
    static Uint64 since;
    static unsigned frames, fields, presented;
    static unsigned long long hwFrames0, hwDraws0, hwVerts0, hwTex0;
    static double hwGpuMs0;
    static int shown;
    static char lastText[96];
    Uint64 now = SDL_GetTicksNS();
    SDL_GPUBlitInfo blit = { .load_op = SDL_GPU_LOADOP_LOAD, .filter = SDL_GPU_FILTER_LINEAR };
    char text[96];
    int showLightning = ffxFeatures.lightningHud && ffxInThunderPlains;
    int showSkip = ffxCutsceneSkipActive;
    int showPauseSkip = ffxPauseSkipPrompt;
    int showToast = ffxHudToastTicks > 0 && *ffxHudToastText;
    int showPerf = ffxPerfmonOn;
    int showMode = ffxFreeCamOn || ffxFeatures.autoBattle;

    if (!sdlSettings.showFps && !showPerf && !showLightning && !showSkip && !showPauseSkip && !showToast && !showMode) {
        shown = 0;
        *lastText = 0;
        return;
    }
    if (!s_Label) {
        s_Label = newTexture(680, 60);
        if (!s_Label || menuImageSize(&image, 680, 60) != 0) {
            return;
        }
    }
    if (showPauseSkip) {
        int style = sdlSettings.buttonPrompts != PROMPTS_AUTO ? sdlSettings.buttonPrompts : sdlGamepadPromptStyle();
        const char *confirm = style == PROMPTS_XBOX ? "A"
                            : style == PROMPTS_NINTENDO ? "B"
                            : style == PROMPTS_PLAYSTATION ? "Cross"
                            : "X";
        const char *resume = style == PROMPTS_KEYBOARD ? "Enter" : "Start";
        snprintf(text, sizeof(text), "[%s] Skip Cutscene   |   [%s] Resume", confirm, resume);
    } else if (showToast) {
        SDL_strlcpy(text, ffxHudToastText, sizeof(text));
    } else if (showSkip) {
        snprintf(text, sizeof(text), "SKIPPING CUTSCENE");
    } else if (showPerf) {
        if (!shown || now - since >= SDL_NS_PER_SECOND / 2) {
            double seconds = (double)(now - since) / SDL_NS_PER_SECOND;
            unsigned long long hf = 0, hd = 0, hv = 0, hp = 0, ht = 0;
            double hms = 0.0;
            if (hwGpuIsOpen()) {
                hwGpuGetFrameStats(&hf, &hd, &hv, &hp, &ht, &hms);
            }
            if (shown && seconds > 0.05 && seconds < 3.0) {
                unsigned fpsCount = (ffxOptions.fpsCap > 0 || ffxOptions.interpolate) ? (sdlPresentCount - presented) : (ffxFrameCount - frames);
                double fps = fpsCount / seconds;
                if (hwGpuIsOpen() && hf > hwFrames0) {
                    unsigned long long df = hf - hwFrames0;
                    unsigned long long dd = (hd - hwDraws0) / df;
                    double kv = (double)(hv - hwVerts0) / ((double)df * 1000.0);
                    double ms = (hms - hwGpuMs0) / (double)df;
                    unsigned long long dt = ht - hwTex0;
                    snprintf(text, sizeof(text), "%.0ffps | hw | %lludrw %.1fkv | %.2fms | tx+%llu",
                             fps, dd, kv, ms, dt);
                } else {
                    snprintf(text, sizeof(text), "%.0f fps | %s | %.0f Hz",
                             fps, ffxRendererName(), (ffxVsyncCount - fields) / seconds);
                }
            } else {
                snprintf(text, sizeof(text), "PERFMON (%s)...", ffxRendererName());
            }
            since = now;
            frames = ffxFrameCount;
            fields = ffxVsyncCount;
            presented = sdlPresentCount;
            hwFrames0 = hf;
            hwDraws0 = hd;
            hwVerts0 = hv;
            hwTex0 = ht;
            hwGpuMs0 = hms;
        } else {
            SDL_strlcpy(text, lastText, sizeof(text));
        }
    } else if (showLightning) {
        snprintf(text, sizeof(text), "Streak: %d   Best: %d   Total: %d", ffxLightningStreak, ffxLightningBest, ffxLightningTotal);
    } else if (showMode && !sdlSettings.showFps) {
        snprintf(text, sizeof(text), "%s%s%s",
                 ffxFreeCamOn ? "FREE CAM" : "",
                 (ffxFreeCamOn && ffxFeatures.autoBattle) ? " | " : "",
                 ffxFeatures.autoBattle ? "AUTO-BATTLE" : "");
    } else if (!shown || now - since >= SDL_NS_PER_SECOND) {
        double seconds = (double)(now - since) / SDL_NS_PER_SECOND;

        if (shown && seconds < 3) {
            unsigned fpsCount = (ffxOptions.fpsCap > 0 || ffxOptions.interpolate) ? (sdlPresentCount - presented) : (ffxFrameCount - frames);
            snprintf(text, sizeof(text), "%.0f fps   %.0f Hz", fpsCount / seconds, (ffxVsyncCount - fields) / seconds);
        } else {
            snprintf(text, sizeof(text), "...");
        }
        since = now;
        frames = ffxFrameCount;
        fields = ffxVsyncCount;
        presented = sdlPresentCount;
    } else {
        SDL_strlcpy(text, lastText, sizeof(text));
    }
    if (!shown || strcmp(text, lastText) != 0) {
        menuPaintLabel(&image, text);
        if (!upload(commands, s_Label, &image)) {
            return;
        }
        SDL_strlcpy(lastText, text, sizeof(lastText));
        shown = 1;
    }
    blit.source.texture = s_Label;
    blit.source.w = 680;
    blit.source.h = 60;
    blit.destination.texture = screen;
    blit.destination.h = h / 24;
    blit.destination.w = (blit.destination.h * 680) / 60;
    if (blit.destination.h && blit.destination.w < w) {
        blit.destination.x = w - blit.destination.w;
        SDL_BlitGPUTexture(commands, &blit);
    }
}

/* ---- input ---- */

static int s_Held = -1;              /* the direction a pad holds, and when it counts again */
static Uint64 s_Again;

static void hold(int input)
{
    if (input != s_Held) {
        s_Held = input;
        s_Again = SDL_GetTicks() + FIRST_REPEAT;
        if (input >= 0) {
            menuInput(&s_Menu, (MenuInput)input);
        }
    }
}

static void repeat(void)
{
    if (s_Held >= 0 && SDL_GetTicks() >= s_Again) {
        s_Again = SDL_GetTicks() + REPEAT;
        menuInput(&s_Menu, (MenuInput)s_Held);
    }
}

static void key(const SDL_KeyboardEvent *e)
{
    int input = -1;

    if (s_Menu.capturing) {
        if (e->scancode == SDL_SCANCODE_ESCAPE) {
            menuInput(&s_Menu, MENU_BACK);
        } else if (!e->repeat) {
            menuBindKey(&s_Menu, e->scancode);
        }
        return;
    }
    switch (e->scancode) {
    case SDL_SCANCODE_UP: input = MENU_UP; break;
    case SDL_SCANCODE_DOWN: input = MENU_DOWN; break;
    case SDL_SCANCODE_LEFT: input = MENU_LEFT; break;
    case SDL_SCANCODE_RIGHT: input = MENU_RIGHT; break;
    default:
        if (e->repeat) {
            return;
        }
    }
    switch (e->scancode) {
    case SDL_SCANCODE_PAGEUP: input = MENU_PREVIOUS; break;
    case SDL_SCANCODE_PAGEDOWN: input = MENU_NEXT; break;
    case SDL_SCANCODE_TAB: input = e->mod & SDL_KMOD_SHIFT ? MENU_PREVIOUS : MENU_NEXT; break;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:
    case SDL_SCANCODE_SPACE: input = MENU_CONFIRM; break;
    case SDL_SCANCODE_ESCAPE: input = MENU_BACK; break;
    case SDL_SCANCODE_DELETE:
    case SDL_SCANCODE_BACKSPACE: input = MENU_CLEAR; break;
    case SDL_SCANCODE_F11:
        s_Menu.s.fullscreen ^= 1;
        s_Menu.changed = s_Menu.dirty = 1;
        break;
    default: break;
    }
    if (input >= 0) {
        menuInput(&s_Menu, (MenuInput)input);
    }
}

static void button(int b)
{
    if (s_Menu.capturing) {
        if (b == SDL_GAMEPAD_BUTTON_GUIDE) {
            menuInput(&s_Menu, MENU_BACK);
        } else {
            menuBindPad(&s_Menu, b);
        }
        return;
    }
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: hold(MENU_UP); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: hold(MENU_DOWN); break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: hold(MENU_LEFT); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: hold(MENU_RIGHT); break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: menuInput(&s_Menu, MENU_PREVIOUS); break;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: menuInput(&s_Menu, MENU_NEXT); break;
    case SDL_GAMEPAD_BUTTON_SOUTH: menuInput(&s_Menu, MENU_CONFIRM); break;
    case SDL_GAMEPAD_BUTTON_EAST:
    case SDL_GAMEPAD_BUTTON_GUIDE: menuInput(&s_Menu, MENU_BACK); break;
    }
}

static void stick(const SDL_GamepadAxisEvent *e)
{
    static int x, y, pulled[2];
    int *trigger;

    if (e->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
        trigger = &pulled[e->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER];
        if (e->value > STICK && !*trigger) {
            *trigger = 1;
            button(e->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? PAD_LEFT_TRIGGER : PAD_RIGHT_TRIGGER);
        } else if (e->value < STICK / 2) {
            *trigger = 0;
        }
        return;
    }
    if (e->axis == SDL_GAMEPAD_AXIS_LEFTX) {
        x = e->value;
    } else if (e->axis == SDL_GAMEPAD_AXIS_LEFTY) {
        y = e->value;
    } else {
        return;
    }
    if (!s_Menu.capturing) {
        hold(y < -STICK ? MENU_UP : y > STICK ? MENU_DOWN : x < -STICK ? MENU_LEFT : x > STICK ? MENU_RIGHT : -1);
    }
}

static void mouse(SDL_Window *window, float x, float y, int click)
{
    int w, h;
    MenuPlace place;

    if (!SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0 || !s_Image.pixels || s_Menu.capturing) {
        return;
    }
    place = menuAt(&s_Image, &s_Menu, x * (float)s_Image.width / (float)w, y * (float)s_Image.height / (float)h);
    if (place.what == MENU_AT_PAGE && click) {
        menuPage(&s_Menu, place.index);
    } else if (place.what == MENU_AT_ACTION) {
        menuSelect(&s_Menu, menuRowCount(&s_Menu), place.index);
    } else if (place.what == MENU_AT_ROW) {
        menuSelect(&s_Menu, place.index, 0);
    }
    if (click && (place.what == MENU_AT_ACTION || place.what == MENU_AT_ROW)) {
        MenuRow row;

        if (place.what == MENU_AT_ROW) {
            menuRow(&s_Menu, place.index, &row);
        }
        if (place.what == MENU_AT_ROW && row.kind == MENU_ROW_STEP && place.side) {
            menuInput(&s_Menu, place.side < 0 ? MENU_LEFT : MENU_RIGHT);
        } else if (place.what != MENU_AT_ROW || row.kind != MENU_ROW_SWITCH || !place.side || (place.side > 0) != row.chosen) {
            menuInput(&s_Menu, MENU_CONFIRM);
        }
    }
}

/* A window that changes its size under a resting mouse also reports a motion; that one must not move the cursor. */
static int mouseMoved(void)
{
    static float lastX, lastY;
    float x, y;
    int moved;

    SDL_GetGlobalMouseState(&x, &y);
    moved = x != lastX || y != lastY;
    lastX = x;
    lastY = y;
    return moved;
}

static void event(SDL_Window *window, const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        key(&e->key);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        button(e->gbutton.button);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e->gbutton.button >= SDL_GAMEPAD_BUTTON_DPAD_UP && e->gbutton.button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
            hold(-1);
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        stick(&e->gaxis);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (mouseMoved()) {
            mouse(window, e->motion.x, e->motion.y, 0);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT) {
            mouse(window, e->button.x, e->button.y, 1);
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        menuScroll(&s_Menu, e->wheel.y > 0 ? -1 : e->wheel.y < 0 ? 1 : 0);
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        sdlEvent(e);
        s_Menu.detectedPrompts = sdlGamepadPromptStyle();
        s_Menu.dirty = 1;
        break;
    default:
        sdlEvent(e);
        break;
    }
}

/* ---- --menu, for tests: "down,right,shot:PATH,escape" ---- */

static const char *s_Script;      /* what is left of it, 0: the player has the keys */

void sdlMenuScript(void)
{
    if (ffxOptions.menuKeys && ffxVsyncCount >= ffxOptions.menuAt) {
        s_Script = ffxOptions.menuKeys;
        ffxOptions.menuKeys = 0;
        sdlMenuRun(sdlWindow());
        s_Script = 0;
    }
}

static void scripted(void)
{
    SDL_Event e = { 0 };
    char word[SETTINGS_PATH];
    size_t n;

    if (!s_Script) {
        return;
    }
    if (!*s_Script) {      /* the keys are used up */
        s_Menu.open = 0;
        return;
    }
    n = strcspn(s_Script, ",");
    snprintf(word, sizeof(word), "%.*s", (int)n, s_Script);
    s_Script += n + (s_Script[n] == ',');
    if (!strncmp(word, "shot:", 5)) {
        if (!s_Image.pixels) {
            return;
        }
        menuPaint(&s_Image, &s_Menu);
        if (pngWritePixels(word + 5, s_Image.pixels, s_Image.width, s_Image.height, s_Image.width) != 0) {
            ffxLog("menu: cannot write %s", word + 5);
        }
        return;
    }
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.scancode = SDL_GetScancodeFromName(word);
    e.key.down = true;
    if (!e.key.scancode) {
        ffxFatal("--menu: there is no key %s", word);
    }
    SDL_PushEvent(&e);
}

/* ---- the menu ---- */

static void openFolder(const char *path)
{
    static const char digits[] = "0123456789ABCDEF";
    char *here = SDL_GetCurrentDirectory(), whole[SETTINGS_PATH * 2], url[SETTINGS_PATH * 6 + 16] = "file://";
    size_t n = strlen(url), i;

    snprintf(whole, sizeof(whole), "%s%s", *path == '/' || (*path && path[1] == ':') || !here ? "" : here, path);
    SDL_free(here);
    if (*whole != '/') {
        url[n++] = '/';
    }
    for (i = 0; whole[i] && n + 4 < sizeof(url); i++) {
        unsigned char c = whole[i] == '\\' ? '/' : (unsigned char)whole[i];

        if (SDL_isalnum(c) || (c && strchr("/:._-~", c))) {
            url[n++] = (char)c;
        } else {
            url[n++] = '%';
            url[n++] = digits[c >> 4];
            url[n++] = digits[c & 15];
        }
    }
    url[n] = 0;
    if (!SDL_OpenURL(url)) {
        menuStatus(&s_Menu, SDL_GetError());
    }
}

/* The save editor of the release lies beside the game or, on macOS, inside its bundle, where the base path is Resources. A build
 * finds the one built in save-editor. Returns a path to free, or 0. */
static char *editorPath(void)
{
    static const char *const places[] = {
#ifdef _WIN32
        "ffx-save-editor.exe", "../save-editor/target/release/ffx-save-editor.exe",
#else
        "../Applications/FFX Save Editor.app/Contents/MacOS/ffx-save-editor", "ffx-save-editor",
        "../save-editor/target/release/ffx-save-editor",
#endif
    };
    const char *base = SDL_GetBasePath();
    SDL_PathInfo info;
    char *path = 0;
    size_t i;

    for (i = 0; base && i < SDL_arraysize(places); i++) {
        if (SDL_asprintf(&path, "%s%s", base, places[i]) >= 0 && SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE) {
            return path;
        }
        SDL_free(path);
        path = 0;
    }
    return 0;
}

static void openEditor(const char *card)
{
    char *path = editorPath();
    const char *args[3];
    SDL_PropertiesID how = SDL_CreateProperties();
    SDL_Process *process;

    args[0] = path;
    args[1] = card;
    args[2] = 0;
    SDL_SetPointerProperty(how, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetBooleanProperty(how, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    process = path ? SDL_CreateProcessWithProperties(how) : 0;
    menuStatus(&s_Menu, process ? "The save editor opens in its own window." : SDL_GetError());
    SDL_DestroyProcess(process);        /* it goes on without the game */
    SDL_DestroyProperties(how);
    SDL_free(path);
}

static void updateProgress(void)
{
    char why[UPDATE_ERROR_MAX];
    int percent, state = updateInstallState(&percent, why, sizeof(why));

    if (state != s_Menu.updateState || percent != s_Menu.updatePercent) {
        if (state != s_Menu.updateState && state == UPDATE_FAILED) {
            ffxLog("update: %s", why);
        }
        s_Menu.updateState = state;
        s_Menu.updatePercent = percent;
        SDL_strlcpy(s_Menu.updateWhy, why, sizeof(s_Menu.updateWhy));
        s_Menu.dirty = 1;
    }
}

static void apply(void)
{
    if (!s_Menu.changed) {
        return;
    }
    s_Menu.changed = 0;
    sdlSettings = s_Menu.s;
    sdlSettingsApply();
    s_Menu.s.fullscreen = sdlSettings.fullscreen;
    sdlSettingsSave();
}

void sdlMenuRun(SDL_Window *window)
{
    SDL_Event e;

    if (s_Menu.open) {
        return;
    }
    ffxPaused = 1;
    sdlSoundPause(1);
    sdlRumble(0, 0);
    s_Menu.s = sdlSettings;
    s_Menu.s.software = !strcmp(ffxRendererName(), "soft") ? 1 : !strcmp(ffxRendererName(), "hw") ? 2 : 0;
    s_Menu.disc = ffxOptions.disc;
    s_Menu.card = ffxOptions.card;
    {
        char *editor = editorPath();

        s_Menu.editor = editor != 0;
        SDL_free(editor);
    }
    s_Menu.detectedPrompts = sdlGamepadPromptStyle();
    s_Menu.debugDiscMask = ffxDebugDiscMask();
    sdlUpdatePoll();
    s_Menu.updateTag[0] = 0;
    if (sdlSettings.checkUpdates) {
        updateGetAvailable(s_Menu.updateTag, sizeof(s_Menu.updateTag));
    }
    s_Menu.updateCan = updateInstallPossible(FFX_VERSION);
    updateProgress();
    s_Held = -1;
    ffxHudToastTicks = 0;
    menuOpen(&s_Menu);
    if (s_Menu.updateTag[0] && s_Menu.updateState == UPDATE_IDLE) {
        char text[128];

        snprintf(text, sizeof(text), "New version %s: see the last row of Graphics.", s_Menu.updateTag);
        menuStatus(&s_Menu, text);
    }
    mouseMoved();
    ffxLog("menu: open");
    while (s_Menu.open) {
        while (s_Menu.open && SDL_PollEvent(&e)) {
            event(window, &e);
        }
        repeat();
        answered();
        apply();
        sdlUpdatePoll();
        if (s_Menu.s.checkUpdates) {
            char avail[UPDATE_TAG_MAX] = "";
            updateGetAvailable(avail, sizeof(avail));
            if (strcmp(s_Menu.updateTag, avail) != 0) {
                SDL_strlcpy(s_Menu.updateTag, avail, sizeof(s_Menu.updateTag));
                s_Menu.dirty = 1;
            }
        } else if (s_Menu.updateTag[0]) {
            s_Menu.updateTag[0] = 0;
            s_Menu.dirty = 1;
        }
        updateProgress();
        switch (s_Menu.want) {
        case MENU_WANT_DISC:
            ask(window);
            break;
        case MENU_WANT_CARD:
            openFolder(s_Menu.card);
            break;
        case MENU_WANT_EDITOR:
            openEditor(s_Menu.card);
            break;
        case MENU_WANT_DEBUG:
            ffxDebugRequest((FfxDebugAction)s_Menu.wantDebug);
            break;
        case MENU_WANT_UPDATE: {
            char url[UPDATE_URL_MAX];

            if (s_Menu.updateState == UPDATE_IDLE && s_Menu.updateCan && updateInstallStart(s_Menu.updateTag) == 0) {
                ffxLog("update: install %s", s_Menu.updateTag);
            } else if (updateBuildReleaseUrl(s_Menu.updateTag, url, sizeof(url)) == 0) {
                SDL_OpenURL(url);
            }
            break;
        }
        case MENU_WANT_QUIT:
            ffxStop("the player quit in the menu");
        }
        s_Menu.want = MENU_WANT_NOTHING;
        if (s_Menu.open) {
            show(window);
            SDL_Delay(10);
            scripted();
        }
    }
    ffxLog("menu: closed");
    sdlSoundPause(0);
    sdlPadRelease();
    sdlRestartClock();
    ffxPaused = 0;
}
