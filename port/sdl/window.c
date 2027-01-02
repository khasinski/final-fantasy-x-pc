/* The window: presents pictures at the rate of a PAL television, and reads the keyboard and controllers. */
#include "sdl.h"
#include "icon.h"
#include "ffx_features.h"
#include "movie_display.h"
#include "../graphics/interp.h"
int TkGetNowEventJumpId(void);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FIELD_NS_NTSC = 16666667, LATE_NS = 200000000 }; /* 60 Hz override for PAL60; late threshold */

static SDL_Window *s_Window;
static SDL_Gamepad *s_Gamepad;
static SDL_GPUTexture *s_Pixels;
static SDL_GPUTransferBuffer *s_Transfer;
static SDL_GPUTexture *s_Enlarged;
static int s_EnlargedWidth, s_EnlargedHeight, s_OpenMenu, s_Release;
static Uint64 s_Next;
static const char *s_Error;
unsigned int sdlPresentCount;

int sdlWindowIsOpen(void)
{
    return s_Window != 0;
}

SDL_Window *sdlWindow(void)
{
    return s_Window;
}

int sdlSpeed(void)
{
    return settingsSpeeds[sdlSettings.speed];
}

int sdlGamepadPromptStyle(void)
{
    if (!s_Gamepad) {
        return PROMPTS_KEYBOARD;
    }
    switch (SDL_GetGamepadType(s_Gamepad)) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return PROMPTS_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE:
        return PROMPTS_XBOX;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return PROMPTS_NINTENDO;
    default:
        return PROMPTS_XBOX;
    }
}

static void presentMode(void)
{
    static const SDL_GPUPresentMode modes[VSYNC_COUNT][2] = {
        /* Auto: the pictures come 50 times a second whatever the screen does, so do not wait for it if that does not tear */
        { SDL_GPU_PRESENTMODE_MAILBOX, SDL_GPU_PRESENTMODE_VSYNC },
        { SDL_GPU_PRESENTMODE_VSYNC, SDL_GPU_PRESENTMODE_VSYNC },
        { SDL_GPU_PRESENTMODE_IMMEDIATE, SDL_GPU_PRESENTMODE_VSYNC },
    };
    static int now = -1;
    SDL_GPUPresentMode mode = modes[sdlSettings.vsync][0];

    if (now == sdlSettings.vsync) {
        return;
    }
    now = sdlSettings.vsync;
    if (!SDL_WindowSupportsGPUPresentMode(sdlDevice(), s_Window, mode)) {
        mode = modes[now][1];
    }
    if (!SDL_SetGPUSwapchainParameters(sdlDevice(), s_Window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode)) {
        ffxLog("window: %s", SDL_GetError());
    }
}

/* A window that has the shape of the picture gets the new one. A size that the player chose otherwise stays. */
static void shape(int from, int to)
{
    int w, h, wanted;
    SDL_Rect room;

    if (from == FFX_ASPECT_AUTO || to == FFX_ASPECT_AUTO ||
        sdlSettings.fullscreen || (SDL_GetWindowFlags(s_Window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) ||
        !SDL_GetWindowSize(s_Window, &w, &h) || SDL_abs(w - (int)((float)h * ffxAspectValue(from) + 0.5f)) > 2) {
        return;
    }
    wanted = (int)((float)h * ffxAspectValue(to) + 0.5f);
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(s_Window), &room) && wanted > room.w) {
        wanted = room.w;
        h = (int)((float)wanted / ffxAspectValue(to) + 0.5f);
    }
    SDL_SetWindowSize(s_Window, wanted, h);
    SDL_SyncWindow(s_Window);
}

void sdlSettingsApply(void)
{
    if (ffxOptions.aspect != sdlSettings.aspect) {
        shape(ffxOptions.aspect, sdlSettings.aspect);
        ffxOptions.aspect = sdlSettings.aspect;
    }
    ffxOptions.wideHudEdge = sdlSettings.wideHudEdge;
    ffxOptions.scale = sdlSettings.resolution + 1;
    ffxOptions.sharpen = sdlSettings.sharpen;
    ffxOptions.bloom = sdlSettings.bloom;
    ffxOptions.colorGrade = sdlSettings.colorGrade;
    ffxOptions.crt = sdlSettings.crt;
    ffxOptions.aniso = sdlSettings.aniso;
    ffxOptions.aa = sdlSettings.aa;
    ffxOptions.smoothPacing = sdlSettings.smoothPacing;
    ffxOptions.cameraSmooth = sdlSettings.cameraSmooth;
    ffxOptions.fpsCap = sdlSettings.fpsCap;
    if (ffxOptions.interpolate != sdlSettings.interpolate) {
        ffxOptions.interpolate = sdlSettings.interpolate;
        ffxInterpReset();
    }
    if (!(SDL_GetWindowFlags(s_Window) & SDL_WINDOW_FULLSCREEN) != !sdlSettings.fullscreen) {
        if (!SDL_SetWindowFullscreen(s_Window, sdlSettings.fullscreen)) {
            ffxLog("window: %s", SDL_GetError());
        }
        SDL_SyncWindow(s_Window);
    }
    presentMode();
    ffxRendererWant(sdlSettings.software == 1 ? "soft" : sdlSettings.software == 2 ? "hw" : "gs");
    sdlFeaturesSync();
    sdlSoundApply();
}

/* On Windows the window gets the icon of the executable, and in a macOS bundle the Dock has the larger icon.icns. */
static void setIcon(void)
{
#ifndef _WIN32
    const char *base = SDL_GetBasePath();
    SDL_Surface *icon;

    if (base && strstr(base, ".app/Contents/")) {
        return;
    }
    icon = SDL_CreateSurfaceFrom(ICON_SIZE, ICON_SIZE, SDL_PIXELFORMAT_ABGR8888, (void *)iconPixels, ICON_SIZE * 4);
    if (!icon || !SDL_SetWindowIcon(s_Window, icon)) {
        ffxLog("window icon: %s", SDL_GetError());
    }
    SDL_DestroySurface(icon);
#else
    (void)iconPixels;
#endif
}

static void openOnMain(void *arg)
{
    SDL_GPUDevice *device;

    (void)arg;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        s_Error = SDL_GetError();
        return;
    }
    s_Window = SDL_CreateWindow("Final Fantasy X", (int)(768 * ffxAspectValue(sdlSettings.aspect) + 0.5f), 768,
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (sdlSettings.fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
    if (!s_Window) {
        s_Error = SDL_GetError();
        return;
    }
    {
        int pw = 0, ph = 0;
        if (SDL_GetWindowSizeInPixels(s_Window, &pw, &ph) && pw > 0 && ph > 0) {
            ffxSetWindowAspect((float)pw / (float)ph);
        }
    }
    setIcon();
    device = sdlDevice();
    if (!device) {
        s_Error = sdlDeviceError();
        return;
    }
    if (!SDL_ClaimWindowForGPUDevice(device, s_Window)) {
        s_Error = SDL_GetError();
        return;
    }
    presentMode();
    SDL_SetGPUAllowedFramesInFlight(device, 2);
}

const char *sdlWindowOpen(void)
{
    s_Error = 0;
    sdlCall(openOnMain, 0);
    return s_Error;
}

/* ---- pictures ---- */

static SDL_GPUTexture *sendPicture(SDL_GPUCommandBuffer *commands, const FfxPicture *picture)
{
    enum { BYTES = FFX_PICTURE_WIDTH * FFX_PICTURE_HEIGHT * 4 };
    SDL_GPUDevice *device = sdlDevice();
    SDL_GPUTextureTransferInfo from = { .pixels_per_row = (Uint32)picture->width, .rows_per_layer = (Uint32)picture->height };
    SDL_GPUTextureRegion to = { .w = (Uint32)picture->width, .h = (Uint32)picture->height, .d = 1 };
    SDL_GPUCopyPass *pass;
    void *map;

    if (!s_Pixels) {
        SDL_GPUTextureCreateInfo info = {
            .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
            .width = FFX_PICTURE_WIDTH, .height = FFX_PICTURE_HEIGHT, .layer_count_or_depth = 1, .num_levels = 1,
        };
        SDL_GPUTransferBufferCreateInfo buffer = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = BYTES };

        s_Pixels = SDL_CreateGPUTexture(device, &info);
        s_Transfer = SDL_CreateGPUTransferBuffer(device, &buffer);
    }
    map = SDL_MapGPUTransferBuffer(device, s_Transfer, true);
    if (!map || !s_Pixels) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    /* Pack the visible rectangle. Some SDL backends treat a partial upload as tightly packed
     * even if pixels_per_row specifies the larger stride of the backing picture. */
    for (int y = 0; y < picture->height; y++) {
        memcpy((u32 *)map + y * picture->width, picture->pixels + y * picture->stride, picture->width * sizeof(u32));
    }
    SDL_UnmapGPUTransferBuffer(device, s_Transfer);
    from.transfer_buffer = s_Transfer;
    to.texture = s_Pixels;
    pass = SDL_BeginGPUCopyPass(commands);
    SDL_UploadToGPUTexture(pass, &from, &to, true);
    SDL_EndGPUCopyPass(pass);
    return s_Pixels;
}

/* For sharp pixels of equal size at any size of the window: first a whole multiple without smoothing, then the rest with it */
static SDL_GPUTexture *enlarge(SDL_GPUCommandBuffer *commands, SDL_GPUTexture *source, int *width, int *height, int srcY, int srcH, Uint32 w, Uint32 h)
{
    int inH = srcH > 0 ? srcH : *height;
    int across = (int)(w + (Uint32)*width - 1) / *width, down = (int)(h + (Uint32)inH - 1) / inH;
    SDL_GPUBlitInfo blit = {
        .source = { .texture = source, .y = (Uint32)srcY, .w = (Uint32)*width, .h = (Uint32)inH },
        .load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_NEAREST,
    };

    across = across > 8 ? 8 : across;
    down = down > 8 ? 8 : down;
    if (across * *width != s_EnlargedWidth || down * inH != s_EnlargedHeight) {
        SDL_GPUTextureCreateInfo info = {
            .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
            .width = (Uint32)(across * *width), .height = (Uint32)(down * inH), .layer_count_or_depth = 1, .num_levels = 1,
        };

        SDL_ReleaseGPUTexture(sdlDevice(), s_Enlarged);
        s_Enlarged = SDL_CreateGPUTexture(sdlDevice(), &info);
        s_EnlargedWidth = s_Enlarged ? across * *width : 0;
        s_EnlargedHeight = s_Enlarged ? down * inH : 0;
    }
    if (!s_Enlarged) {
        return source;
    }
    blit.destination.texture = s_Enlarged;
    blit.destination.w = (Uint32)s_EnlargedWidth;
    blit.destination.h = (Uint32)s_EnlargedHeight;
    SDL_BlitGPUTexture(commands, &blit);
    *width = s_EnlargedWidth;
    *height = s_EnlargedHeight;
    return s_Enlarged;
}

extern int g_MovieMode;
static float s_ShownAspect;

static void computeFrameCrop(const FfxDisplayState *display, int height, float *outAspect, int *outSrcY, int *outSrcH)
{
    float aspect = ffxAspectValue(display->aspect);
    int srcY = 0, srcH = height;

    if (ffxOptions.aspect != FFX_ASPECT_4_3 && display->aspect == FFX_ASPECT_4_3 && g_MovieMode != 2) {      /* 2: a film behind a scene, not to be cut */
        int cTop = 0, cBot = 0, mw = 0, mh = 0;
        if (ffxMovieCrop(&cTop, &cBot, &mw, &mh) && mh > 0) {
            int activeH = mh - cTop - cBot;
            if (activeH > mh / 2) {
                float fmvAspect = (4.0f / 3.0f) * ((float)mh / (float)activeH);      /* the whole frame is 4:3 */
                float maxAspect = ffxAspectValue(ffxOptions.aspect);
                if (fmvAspect > maxAspect) {      /* leave the part of the bars that the window needs */
                    fmvAspect = maxAspect;
                    activeH = (int)((float)mh * (4.0f / 3.0f) / maxAspect + 0.5f);
                    cTop = (mh - activeH) / 2;
                    cBot = mh - activeH - cTop;
                }
                if (fmvAspect > aspect) {
                    aspect = fmvAspect;
                    srcY = (cTop * height) / mh;
                    srcH = height - ((cTop + cBot) * height) / mh;
                }
            }
        }
    }
    if (aspect != s_ShownAspect) {
        s_ShownAspect = aspect;
        if (getenv("FFX_LOG_ASPECT")) {
            ffxLog("window aspect: %.3f, rows %d+%d of %d", aspect, srcY, srcH, height);
        }
    }
    *outAspect = aspect;
    *outSrcY = srcY;
    *outSrcH = srcH;
}

typedef struct Shown {
    const FfxDisplayState *display;
    SdlPicture picture;
    const char *name;
} Shown;

static void present(const Shown *shown)
{
    SDL_GPUCommandBuffer *commands;
    SDL_GPUTexture *source, *screen = 0;
    const FfxPicture *pixels = 0;
    Uint32 w = 0, h = 0;
    int width = 0, height = 0;

    commands = SDL_AcquireGPUCommandBuffer(sdlDevice());
    if (!commands) {
        return;
    }
    source = gpuDisplay(commands, shown->display, &width, &height);
    if (!source) {
        pixels = shown->picture();
        if (pixels && pixels->width && pixels->height) {
            source = sendPicture(commands, pixels);
            width = pixels->width;
            height = pixels->height;
        }
    }
    /* Submit scene + post-processing immediately so the GPU rasterizes in parallel
     * with the VSync swapchain wait instead of idling until after VBlank. */
    SDL_SubmitGPUCommandBuffer(commands);
    commands = SDL_AcquireGPUCommandBuffer(sdlDevice());
    if (!commands) {
        return;
    }
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(commands, s_Window, &screen, &w, &h)) {
        ffxLog("window: %s", SDL_GetError());
    }
    if (screen && source && w > 0 && h > 0 && width > 0 && height > 0) {
        /* the picture fills a screen of this shape, whatever its number of pixels */
        float aspect;
        int srcY, srcH;
        ffxSetWindowAspect((float)w / (float)h);
        computeFrameCrop(shown->display, height, &aspect, &srcY, &srcH);
        float across = (float)h * aspect;
        SDL_GPUBlitInfo blit = {
            .source = { .texture = source, .y = (Uint32)srcY, .w = (Uint32)width, .h = (Uint32)srcH }, .load_op = SDL_GPU_LOADOP_CLEAR,
            .clear_color = { 0, 0, 0, 1 }, .filter = SDL_GPU_FILTER_LINEAR,
        };

        blit.destination.texture = screen;
        blit.destination.w = (float)w > across ? (Uint32)(across + 0.5f) : w;
        blit.destination.h = (float)w > across ? h : (Uint32)((float)w / aspect + 0.5f);
        blit.destination.h = blit.destination.h > h ? h : blit.destination.h;
        blit.destination.x = (w - blit.destination.w) / 2;
        blit.destination.y = (h - blit.destination.h) / 2;
        if (sdlSettings.scaling == SCALING_PIXELS) {
            blit.filter = SDL_GPU_FILTER_NEAREST;
        } else if (sdlSettings.scaling == SCALING_SHARP && blit.destination.w && blit.destination.h) {
            SDL_GPUTexture *enlarged = enlarge(commands, source, &width, &height, srcY, srcH, blit.destination.w, blit.destination.h);
            if (enlarged != source) {
                blit.source.texture = enlarged;
                blit.source.y = 0;
                blit.source.w = (Uint32)width;
                blit.source.h = (Uint32)height;
            }
        }
        SDL_BlitGPUTexture(commands, &blit);
        /* Match side pillarboxes on the white SquareSoft logo screen (event 348) to its exact edge color */
        if (blit.destination.x > 0 && TkGetNowEventJumpId() == 348 && width > 16 && height > 0) {
            Uint32 overlap = blit.destination.w > 16 ? 8 : 0;
            SDL_GPUBlitInfo side = {
                .source = { .texture = blit.source.texture, .x = 8, .y = 0, .w = 1, .h = (Uint32)height },
                .destination = { .texture = screen, .x = 0, .y = blit.destination.y, .w = blit.destination.x + overlap, .h = blit.destination.h },
                .load_op = SDL_GPU_LOADOP_LOAD, .filter = SDL_GPU_FILTER_NEAREST,
            };
            SDL_BlitGPUTexture(commands, &side);
            side.source.x = (Uint32)(width - 12);
            side.destination.x = blit.destination.x + blit.destination.w - overlap;
            side.destination.w = w - side.destination.x;
            if (side.destination.w > 0) {
                SDL_BlitGPUTexture(commands, &side);
            }
        }
    } else if (screen) {
        SDL_GPUColorTargetInfo target = { .texture = screen, .clear_color = { 0, 0, 0, 1 }, .load_op = SDL_GPU_LOADOP_CLEAR,
                                          .store_op = SDL_GPU_STOREOP_STORE };

        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(commands, &target, 1, 0));
    }
    if (screen) {
        sdlShowRate(commands, screen, w, h);
        sdlPresentCount++;
    }
    SDL_SubmitGPUCommandBuffer(commands);
}

static void presentSubframe(const Shown *shown, float alpha)
{
    SDL_GPUCommandBuffer *commands;
    SDL_GPUTexture *source, *screen = 0;
    Uint32 w = 0, h = 0;
    int width = 0, height = 0;

    commands = SDL_AcquireGPUCommandBuffer(sdlDevice());
    if (!commands) {
        return;
    }
    source = gpuDisplayInterpolated(commands, alpha, &width, &height);
    if (!source) {
        SDL_CancelGPUCommandBuffer(commands);
        return;
    }
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(commands, s_Window, &screen, &w, &h)) {
        ffxLog("window: %s", SDL_GetError());
    }
    if (screen && source && w > 0 && h > 0 && width > 0 && height > 0) {
        float aspect;
        int srcY, srcH;
        ffxSetWindowAspect((float)w / (float)h);
        computeFrameCrop(shown->display, height, &aspect, &srcY, &srcH);
        float across = (float)h * aspect;
        SDL_GPUBlitInfo blit = {
            .source = { .texture = source, .y = (Uint32)srcY, .w = (Uint32)width, .h = (Uint32)srcH }, .load_op = SDL_GPU_LOADOP_CLEAR,
            .clear_color = { 0, 0, 0, 1 }, .filter = SDL_GPU_FILTER_LINEAR,
        };

        blit.destination.texture = screen;
        blit.destination.w = (float)w > across ? (Uint32)(across + 0.5f) : w;
        blit.destination.h = (float)w > across ? h : (Uint32)((float)w / aspect + 0.5f);
        blit.destination.h = blit.destination.h > h ? h : blit.destination.h;
        blit.destination.x = (w - blit.destination.w) / 2;
        blit.destination.y = (h - blit.destination.h) / 2;
        if (sdlSettings.scaling == SCALING_PIXELS) {
            blit.filter = SDL_GPU_FILTER_NEAREST;
        } else if (sdlSettings.scaling == SCALING_SHARP && blit.destination.w && blit.destination.h) {
            SDL_GPUTexture *enlarged = enlarge(commands, source, &width, &height, srcY, srcH, blit.destination.w, blit.destination.h);
            if (enlarged != source) {
                blit.source.texture = enlarged;
                blit.source.y = 0;
                blit.source.w = (Uint32)width;
                blit.source.h = (Uint32)height;
            }
        }
        SDL_BlitGPUTexture(commands, &blit);
        /* Match side pillarboxes on the white SquareSoft logo screen (event 348) to its exact edge color */
        if (blit.destination.x > 0 && TkGetNowEventJumpId() == 348 && width > 16 && height > 0) {
            Uint32 overlap = blit.destination.w > 16 ? 8 : 0;
            SDL_GPUBlitInfo side = {
                .source = { .texture = blit.source.texture, .x = 8, .y = 0, .w = 1, .h = (Uint32)height },
                .destination = { .texture = screen, .x = 0, .y = blit.destination.y, .w = blit.destination.x + overlap, .h = blit.destination.h },
                .load_op = SDL_GPU_LOADOP_LOAD, .filter = SDL_GPU_FILTER_NEAREST,
            };
            SDL_BlitGPUTexture(commands, &side);
            side.source.x = (Uint32)(width - 12);
            side.destination.x = blit.destination.x + blit.destination.w - overlap;
            side.destination.w = w - side.destination.x;
            if (side.destination.w > 0) {
                SDL_BlitGPUTexture(commands, &side);
            }
        }
        sdlShowRate(commands, screen, w, h);
        sdlPresentCount++;
    }
    SDL_SubmitGPUCommandBuffer(commands);
}

void sdlEvent(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_QUIT:
        ffxStop("the window was closed");
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        sdlSoundApply();
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!s_Gamepad) {
            s_Gamepad = SDL_OpenGamepad(e->gdevice.which);
            ffxLog("controller: %s", s_Gamepad ? SDL_GetGamepadName(s_Gamepad) : SDL_GetError());
            if (s_Gamepad && ffxVsyncCount > 15 && !ffxOptions.shotCount &&
                !ffxOptions.menuKeys && !ffxOptions.dumpVideo && !ffxOptions.fast) {
                ffxHudToast("Controller: Guide / L3+R3 for Settings");
                ffxHudToastTicks = 250;
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (s_Gamepad && e->gdevice.which == SDL_GetGamepadID(s_Gamepad)) {
            SDL_CloseGamepad(s_Gamepad);
            s_Gamepad = 0;
            ffxLog("the controller is gone");
        }
        break;
    }
}

static void events(void)
{
    SDL_Event e;

    sdlUpdatePoll();
    while (!s_OpenMenu && SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.repeat) {
                break;
            }
            if (e.key.scancode == SDL_SCANCODE_F2) {
                ffxRendererNext();
            } else if (e.key.scancode == SDL_SCANCODE_F3) {
                sdlSettings.speed = (sdlSettings.speed + 1) % SPEED_COUNT;
                sdlSoundApply();
                sdlSettingsSave();
                ffxLog("speed: %d%%", sdlSpeed());
            } else if (e.key.scancode == SDL_SCANCODE_F4) {
                ffxPerfmonOn = !ffxPerfmonOn;
                ffxLog("perfmon: %s", ffxPerfmonOn ? "ON" : "OFF");
            } else if (e.key.scancode == SDL_SCANCODE_F5) {
                ffxCutsceneSkipToggle();
            } else if (e.key.scancode == SDL_SCANCODE_F6) {
                ffxQuickSaveRequest();
            } else if (e.key.scancode == SDL_SCANCODE_F7) {
                ffxAutoBattleToggle();
                sdlSettings.autoBattle = ffxFeatures.autoBattle;
                sdlSettingsSave();
            } else if (e.key.scancode == SDL_SCANCODE_F8) {
                ffxFreeCamToggle();
            } else if (e.key.scancode == SDL_SCANCODE_F9) {
                ffxQuickLoadRequest();
            } else if (e.key.scancode == SDL_SCANCODE_F10) {
                ffxSaveSphereRequest();
            } else if (e.key.scancode == SDL_SCANCODE_F11) {
                sdlSettings.fullscreen = !(SDL_GetWindowFlags(s_Window) & SDL_WINDOW_FULLSCREEN);
                SDL_SetWindowFullscreen(s_Window, sdlSettings.fullscreen);
                sdlSettingsSave();
            } else if (ffxFreeCamOn && (e.key.scancode == SDL_SCANCODE_EQUALS || e.key.scancode == SDL_SCANCODE_KP_PLUS)) {
                ffxFreeCamDrive(0, 0, 0, 0, 0, 1);
            } else if (ffxFreeCamOn && (e.key.scancode == SDL_SCANCODE_MINUS || e.key.scancode == SDL_SCANCODE_KP_MINUS)) {
                ffxFreeCamDrive(0, 0, 0, 0, 0, -1);
            } else if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                s_OpenMenu = 1;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            /* not every system hands over the Guide button */
            if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE ||
                (s_Gamepad && SDL_GetGamepadButton(s_Gamepad, SDL_GAMEPAD_BUTTON_LEFT_STICK) &&
                 SDL_GetGamepadButton(s_Gamepad, SDL_GAMEPAD_BUTTON_RIGHT_STICK))) {
                s_OpenMenu = 1;
            }
            break;
        default:
            sdlEvent(&e);
            break;
        }
    }
    if (s_OpenMenu) {
        s_OpenMenu = 0;
        sdlMenuRun(s_Window);
    }
    sdlMenuScript();
}

/* The player looks at another window */
static void background(void)
{
    if (!sdlSettings.pauseInBackground || (SDL_GetWindowFlags(s_Window) & SDL_WINDOW_INPUT_FOCUS)) {
        return;
    }
    ffxPaused = 1;
    sdlSoundPause(1);
    sdlRumble(0, 0);
    while (!(SDL_GetWindowFlags(s_Window) & SDL_WINDOW_INPUT_FOCUS)) {
        SDL_WaitEventTimeout(0, 100);
        events();
    }
    sdlSoundPause(0);
    sdlRestartClock();
    ffxPaused = 0;
}

/* ---- time ---- */

void sdlRestartClock(void)
{
    s_Next = SDL_GetTicksNS();
}

int sdlFastForward(void)
{
    return ffxOptions.fast || ffxCutsceneSkipActive || SDL_GetKeyboardState(0)[SDL_SCANCODE_TAB];
}

static double targetDisplayHz(void)
{
    if (ffxOptions.fpsCap == FPS_60) {
        return 60.0;
    }
    if (ffxOptions.fpsCap == FPS_120) {
        return 120.0;
    }
    if (ffxOptions.fpsCap == FPS_144) {
        return 144.0;
    }
    if (ffxOptions.fpsCap == FPS_MONITOR || (ffxOptions.fpsCap == FPS_ORIGINAL && ffxOptions.interpolate)) {
        SDL_DisplayID display = SDL_GetDisplayForWindow(s_Window);
        const SDL_DisplayMode *mode = display ? SDL_GetCurrentDisplayMode(display) : NULL;

        if (mode && mode->refresh_rate > 30.0f) {
            return (double)mode->refresh_rate;
        }
        return 120.0;
    }
    return 0.0;
}

static void pace(const Shown *shown)
{
    enum { SPIN_NS = 500000 }; /* 0.5 ms precision spin finish for 60/120Hz displays */
    Uint64 now = SDL_GetTicksNS();
    s64 fieldNs = ffxFeatures.pal60 ? FIELD_NS_NTSC : (s64)ffxRegion->fieldNs;
    Uint64 tickNs = (Uint64)((fieldNs + sdlSoundAdjust()) / (sdlSpeed() / 100.0));
    double targetHz = targetDisplayHz();

    if (sdlFastForward()) {
        s_Next = now;
        return;
    }
    s_Next += tickNs;
    if (now > s_Next + LATE_NS || s_Next > now + LATE_NS) {
        s_Next = now;
        return;
    }
    if (targetHz > 0.0 && now < s_Next && tickNs > 0) {
        Uint64 tickStart = s_Next - tickNs;
        Uint64 subNs = (Uint64)(1000000000.0 / targetHz);
        Uint64 nextSub = now + subNs;

        while (nextSub + subNs / 2 < s_Next) {
            Uint64 cur = SDL_GetTicksNS();
            if (cur < nextSub) {
                if (nextSub - cur > SPIN_NS) {
                    SDL_DelayPrecise(nextSub - cur - SPIN_NS);
                }
                while (SDL_GetTicksNS() < nextSub) {
                }
            }
            events();
            if (ffxPaused) {
                return;
            }
            cur = SDL_GetTicksNS();
            if (cur >= s_Next) {
                return;
            }
            float alpha = (float)(cur - tickStart) / (float)tickNs;
            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;
            presentSubframe(shown, alpha);
            nextSub += subNs;
        }
    }
    now = SDL_GetTicksNS();
    if (now < s_Next) {
        if (ffxOptions.smoothPacing || targetHz > 0.0) {
            if (s_Next - now > SPIN_NS) {
                SDL_DelayPrecise(s_Next - now - SPIN_NS);
            }
            while (SDL_GetTicksNS() < s_Next) {
            }
        } else {
            SDL_DelayPrecise(s_Next - now);
        }
    }
}

static void title(const char *name)
{
    static const char *last;

    if (name != last) {
        char text[64];

        last = name;
        snprintf(text, sizeof(text), "Final Fantasy X (%s)", name);
        SDL_SetWindowTitle(s_Window, text);
    }
}

static void vsyncOnMain(void *arg)
{
    static Uint64 s_LastTurboPresent;
    static int s_MenuHintShown;
    const Shown *shown = arg;
    int turbo = sdlFastForward() || sdlSpeed() > 100;
    Uint64 now = SDL_GetTicksNS();

    title(shown->name);
    /* During Tab fast-forward or >100% speed, present at most ~60 Hz so VSync never throttles turbo. */
    if (!turbo || now - s_LastTurboPresent >= FIELD_NS_NTSC) {
        present(shown);
        s_LastTurboPresent = now;
    }
    events();
    if (!s_MenuHintShown && ffxVsyncCount >= 5) {
        s_MenuHintShown = 1;
        if (!ffxOptions.shotCount && !ffxOptions.menuKeys && !ffxOptions.dumpVideo && !ffxOptions.fast) {
            ffxHudToast(s_Gamepad ? "Settings Menu: Guide / L3+R3 or Esc" : "Press Esc for Settings Menu");
            ffxHudToastTicks = 250;
        }
    }
    background();
    pace(shown);
}

void sdlWindowVsync(const FfxDisplayState *display, SdlPicture picture, const char *name)
{
    Shown shown = { display, picture, name };

    sdlCall(vsyncOnMain, &shown);
}

/* ---- input ---- */

static u8 axis(int value)      /* -32768 to 32767 -> 0 to 255 */
{
    return (u8)((value + 32768) >> 8);
}

static int pressed(int button)
{
    if (!s_Gamepad) {
        return 0;
    }
    if (button == PAD_LEFT_TRIGGER || button == PAD_RIGHT_TRIGGER) {
        return SDL_GetGamepadAxis(s_Gamepad, button == PAD_LEFT_TRIGGER ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8192;
    }
    return SDL_GetGamepadButton(s_Gamepad, (SDL_GamepadButton)button);
}

void sdlPadRelease(void)
{
    s_Release = 1;
}

static void padOnMain(void *arg)
{
    static const SDL_GamepadAxis axes[4] = { SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY };
    struct Pad { u16 *buttons; u8 *stick; } *pad = arg;
    const bool *down = SDL_GetKeyboardState(0);
    u16 buttons = 0;
    int i;

    if (ffxFreeCamOn) {
        /* While Free Camera is active, route WASD/QE/Arrows & gamepad sticks to camera flight
         * and suppress normal game input so the player character stays put. */
        float fwd = (down[SDL_SCANCODE_W] ? 1.0f : 0.0f) - (down[SDL_SCANCODE_S] ? 1.0f : 0.0f);
        float right = (down[SDL_SCANCODE_D] ? 1.0f : 0.0f) - (down[SDL_SCANCODE_A] ? 1.0f : 0.0f);
        float up = (down[SDL_SCANCODE_E] || down[SDL_SCANCODE_SPACE] ? 1.0f : 0.0f) -
                   (down[SDL_SCANCODE_Q] || down[SDL_SCANCODE_LCTRL] ? 1.0f : 0.0f);
        float yaw = ((down[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f) - (down[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f)) * 0.045f;
        float pitch = ((down[SDL_SCANCODE_UP] ? 1.0f : 0.0f) - (down[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f)) * 0.035f;
        if (s_Gamepad) {
            int lx = SDL_GetGamepadAxis(s_Gamepad, SDL_GAMEPAD_AXIS_LEFTX);
            int ly = SDL_GetGamepadAxis(s_Gamepad, SDL_GAMEPAD_AXIS_LEFTY);
            int rx = SDL_GetGamepadAxis(s_Gamepad, SDL_GAMEPAD_AXIS_RIGHTX);
            int ry = SDL_GetGamepadAxis(s_Gamepad, SDL_GAMEPAD_AXIS_RIGHTY);
            if (abs(lx) > 6000) right += (float)lx / 32768.0f;
            if (abs(ly) > 6000) fwd -= (float)ly / 32768.0f;
            if (abs(rx) > 6000) yaw += ((float)rx / 32768.0f) * 0.055f;
            if (abs(ry) > 6000) pitch -= ((float)ry / 32768.0f) * 0.045f;
            if (SDL_GetGamepadButton(s_Gamepad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) up += 1.0f;
            if (SDL_GetGamepadButton(s_Gamepad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) up -= 1.0f;
        }
        ffxFreeCamDrive(fwd, right, up, yaw, pitch, 0);
        return;
    }

    for (i = 0; i < PAD_BUTTONS; i++) {
        if (down[sdlSettings.keys[i]] || pressed(sdlSettings.pads[i])) {
            buttons |= (u16)(1 << i);
        }
    }
    {
        /* Dedicated Soft reset binding: hold ~0.5s (25 vsyncs) to send L1+R1+L2+R2+Start+Select. */
        static int softResetHeld;
        int srDown = (sdlSettings.softResetKey > 0 && down[sdlSettings.softResetKey]) ||
                     (sdlSettings.softResetPad >= 0 && pressed(sdlSettings.softResetPad));

        if (srDown) {
            if (++softResetHeld >= 25) {
                buttons |= (u16)((1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 8) | (1 << 11));
            }
        } else {
            softResetHeld = 0;
        }
    }
    if (s_Release && buttons) {
        return;
    }
    s_Release = 0;
    *pad->buttons |= buttons;
    for (i = 0; i < 4; i++) {
        const int *keys = &sdlSettings.keys[PAD_BUTTONS + i * 2];
        int value = s_Gamepad ? SDL_GetGamepadAxis(s_Gamepad, axes[i]) : 0;

        if (down[keys[0]] != down[keys[1]]) {
            pad->stick[i] = down[keys[0]] ? 0 : 255;
        } else if (abs(value) > 6000) {      /* smaller: the stick at rest; a script's value stays */
            pad->stick[i] = axis(value);
        }
    }
}

static void rumbleOnMain(void *arg)
{
    enum { LASTS = 500, AGAIN = 250 };
    static Uint64 since;
    static int last[2];
    const int *motors = arg;

    if (!s_Gamepad || (motors[0] == last[0] && motors[1] == last[1] && (!(motors[0] | motors[1]) || SDL_GetTicks() - since < AGAIN))) {
        return;
    }
    since = SDL_GetTicks();
    memcpy(last, motors, sizeof(last));
    SDL_RumbleGamepad(s_Gamepad, (Uint16)(motors[0] * 257 * sdlSettings.vibration / VIBRATION_STEPS),
                      (Uint16)(motors[1] * 257 * sdlSettings.vibration / VIBRATION_STEPS), LASTS);
}

void sdlRumble(int large, int small)
{
    int motors[2] = { large, small };

    if (s_Window) {
        sdlCall(rumbleOnMain, motors);
    }
}

void sdlPad(u16 *buttons, u8 stick[4])
{
    struct Pad { u16 *buttons; u8 *stick; } pad = { buttons, stick };

    if (s_Window) {
        sdlCall(padOnMain, &pad);
    }
}
