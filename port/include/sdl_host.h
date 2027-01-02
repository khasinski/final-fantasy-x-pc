#ifndef FFX_SDL_HOST_H
#define FFX_SDL_HOST_H

/* The window, the GPU and the controllers, through SDL 3. Only built with the CMake option FFX_SDL; the files are in port/sdl. */
#include "common.h"
#include "ffx/types.h"
#include "renderer.h"

/* Window systems want their calls on the thread that main() runs on, but the game's threads are coroutines with stacks of their
 * own. So the game runs in a coroutine, and main()'s stack serves the calls below. Does not return. */
void sdlRun(void (*game)(void));
int sdlRunning(void);                              /* sdlRun was called */
void sdlCall(void (*fn)(void *arg), void *arg);    /* runs fn on main()'s stack; from anywhere */

/* window.c */
typedef const FfxPicture *(*SdlPicture)(void);
const char *sdlWindowOpen(void);                   /* 0, or why not */
int sdlWindowIsOpen(void);
/* At a vertical blank: shows what the display controller shows, reads keys and controllers, and waits until 1/50 s has passed.
 * picture is called for the pixels if the module that draws does not have them on the GPU; name stands in the title. */
void sdlWindowVsync(const FfxDisplayState *display, SdlPicture picture, const char *name);
/* What is pressed on the keyboard and the first controller, added to a state as libpad has it: bits 1 if pressed */
void sdlPad(u16 *buttons, u8 stick[4]);
/* The controller's two motors, 0 to 255 */
void sdlRumble(int large, int small);

/* menu.c: before the window opens. An interactive run reads the player's settings and has a memory card without --card. */
void sdlSettingsStart(int interactive);
const char *sdlAskDisc(void);                      /* the image of the settings, or asks for one; 0: the player gave up */

/* audio.c: count samples for two loudspeakers, 48000 in a second */
void sdlSoundReport(void);
void sdlSound(const s16 *data, u32 count);
int sdlTurboNormalAudio(void);
u32 sdlTurboAudioSamplesDue(u32 maxPerVsync);

#endif
