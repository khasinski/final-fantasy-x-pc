/* Pictures for wide screens. The frame buffer keeps its size: a scene is drawn narrower and shown wider. The projections of the game
 * use ffxWide; windows and texts, which have fixed places, are made narrower by the front end of the renderer. Movies and the
 * full-screen menus have loops of their own that never announce a scene; they stay as they are, on a 4:3 screen. */
#include "platform.h"
#include "backend.h"
#include "ffx/host_hooks.h"
#include "ffx/types_save.h"
#include <string.h>

void op_view_screen_set(void);
int TkGetNowEventJumpId(void);
SaveData *TkGetSaveEventAddress(void);

const char *const ffxAspectNames[FFX_ASPECTS] = { "4:3", "16:10", "16:9", "21:9", "auto" };
const float ffxAspects[FFX_ASPECTS] = { 4.0f / 3.0f, 16.0f / 10.0f, 16.0f / 9.0f, 64.0f / 27.0f, 16.0f / 9.0f };      /* 21:9 is 2560 x 1080 */

float ffxWide = 1.0f;
static int s_Part, s_Aspect, s_Painted, s_Force43;
static float s_WindowAspect = 16.0f / 9.0f;

void ffxSetWindowAspect(float aspect)
{
    if (aspect < 4.0f / 3.0f) {
        aspect = 4.0f / 3.0f;
    } else if (aspect > 32.0f / 9.0f) {
        aspect = 32.0f / 9.0f;
    }
    s_WindowAspect = aspect;
}

float ffxAspectValue(int aspect)
{
    if (aspect == FFX_ASPECT_AUTO) {
        return s_WindowAspect;
    }
    if (aspect < 0 || aspect >= FFX_ASPECTS) {
        return ffxAspects[FFX_ASPECT_4_3];
    }
    return ffxAspects[aspect];
}

int ffxAspectSelect(const char *name)
{
    int i;

    if (!strcmp(name, "window")) {
        ffxOptions.aspect = FFX_ASPECT_AUTO;
        return 0;
    }
    for (i = 0; i < FFX_ASPECTS; i++) {
        if (!strcmp(name, ffxAspectNames[i])) {
            ffxOptions.aspect = i;
            return 0;
        }
    }
    return -1;
}

void ffxWidePainted(void)
{
    s_Painted = 1;
}

void ffxWideForce43(void)
{
    s_Force43 = 1;
}

int ffxWideHudEdge(void)
{
    return ffxOptions.wideHudEdge;
}

void ffxWideHudShift(int pixels)
{
    if (ffxGraphics->hudShift) {
        ffxGraphics->hudShift(pixels);
    }
}

void ffxWidePart(int part)
{
    int solid = ffxGraphics->solid ? ffxGraphics->solid() : 1;      /* since the last part began */

    solid |= s_Painted;
    s_Painted = 0;
    if (part == FFX_WIDE_WINDOWS && !solid) {
        part = FFX_WIDE_OFF;      /* the title and other pictures without a scene behind them: made for 4:3 */
    }
    s_Part = part;
    ffxWideHudShift(0);
    if (ffxGraphics->squeeze) {
        ffxGraphics->squeeze(part == FFX_WIDE_WINDOWS ? ffxWide : 1.0f);
    }
}

int ffxWideSwap(void)
{
    const SaveData *save = TkGetSaveEventAddress();
    int logoScreen = TkGetNowEventJumpId() == 348 || (save && save->location.map == 692);
    int force43 = logoScreen || s_Force43;
    /* Match the aspect of the frame that JUST finished rendering (rendered with current ffxWide),
     * not the next frame's logoScreen/force43 flag — prevents 1-frame stretching on transitions. */
    int wide = (ffxWide != 1.0f && s_Part != FFX_WIDE_OFF && s_Aspect != FFX_ASPECT_4_3) ? s_Aspect : FFX_ASPECT_4_3;
    float wantWide;

    s_Force43 = 0;
    ffxWidePart(FFX_WIDE_OFF);
    if (s_Aspect != ffxOptions.aspect) {      /* only between two frames */
        s_Aspect = ffxOptions.aspect;
    }
    wantWide = (force43 || s_Aspect == FFX_ASPECT_4_3) ? 1.0f : ffxAspects[FFX_ASPECT_4_3] / ffxAspectValue(s_Aspect);
    if (ffxWide != wantWide) {
        ffxWide = wantWide;
        op_view_screen_set();
    }
    return wide;
}
