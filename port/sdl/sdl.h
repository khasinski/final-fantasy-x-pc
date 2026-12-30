#ifndef FFX_SDL_H
#define FFX_SDL_H

/* Internal interface of port/sdl. Everything here runs on main()'s stack (sdlCall). */
#include "sdl_host.h"
#include "../platform/platform.h"
#include "../platform/host.h"
#include "renderer.h"
#include "settings.h"
#include <SDL3/SDL.h>

/* window.c */
extern unsigned int sdlPresentCount;
int sdlFastForward(void);
SDL_Window *sdlWindow(void);
void sdlEvent(const SDL_Event *e);        /* what does not depend on the menu: controllers, closing the window */
void sdlSettingsApply(void);              /* sdlSettings has changed */
void sdlPadRelease(void);                 /* the game does not see what is pressed now until it is released */
int sdlSpeed(void);                       /* percent */
int sdlGamepadPromptStyle(void);          /* PROMPTS_PLAYSTATION / XBOX / NINTENDO / KEYBOARD */

/* audio.c */
void sdlSoundPause(int pause);
void sdlSoundApply(void);

/* menu.c */
extern Settings sdlSettings;
void sdlSettingsSave(void);
void sdlUpdatePoll(void);
void sdlFeaturesSync(void);
void sdlMenuRun(SDL_Window *window);      /* returns when the player goes on */
void sdlMenuScript(void);                 /* --menu */
void sdlShowRate(SDL_GPUCommandBuffer *commands, SDL_GPUTexture *screen, Uint32 w, Uint32 h);

void sdlRestartClock(void);    /* after opening or refilling the audio device */
int sdlSoundAdjust(void);      /* nanoseconds to add to the next field */

/* gpu.c: one device for the renderer and the window. NULL if there is none; sdlDeviceError says why. */
SDL_GPUDevice *sdlDevice(void);
const char *sdlDeviceError(void);
void gpuShaderCode(SDL_GPUShaderCreateInfo *info, const unsigned int *spirv, size_t spirvSize, const char *msl,
                   const char *hlsl, const char *profile);
void gpuFreeCode(const SDL_GPUShaderCreateInfo *info);
void gpuEnsurePostPipelines(void);
/* hw_gpu.c: native hardware GPU renderer */
int hwGpuIsOpen(void);
void hwGpuGetFrameStats(unsigned long long *frames, unsigned long long *draws, unsigned long long *verts,
                        unsigned long long *passes, unsigned long long *texUploads, double *gpuMs);
SDL_GPUTexture *hwGpuDisplay(SDL_GPUCommandBuffer *commands, const FfxDisplayState *display, int *width, int *height);
/* If a GPU renderer (gs or hw) is on: puts the picture of the display controller into a texture, without a detour through main memory.
 * Returns the texture and its size, or 0. Work that waits is recorded into the command buffer first. */
SDL_GPUTexture *gpuDisplay(SDL_GPUCommandBuffer *commands, const FfxDisplayState *display, int *width, int *height);
SDL_GPUTexture *gpuDisplayInterpolated(SDL_GPUCommandBuffer *commands, float alpha, int *width, int *height);
void gpuSubmitted(void);      /* the command buffer of gpuDisplay was submitted */

#endif
