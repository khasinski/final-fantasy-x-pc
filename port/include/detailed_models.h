#ifndef FFX_DETAILED_MODELS_H
#define FFX_DETAILED_MODELS_H

/* Runtime detailed character model substitution (shadow Chr in dedicated host arena).
 * Keeps the game's low-poly Chr untouched in PS2 32 MB RAM so physics, saves, and
 * Cache_SweepBG memory budgets are unaffected, while rendering detailed cutscene
 * models (c101-c108, wedding c121/c122) live with articulated fingers, voice-driven
 * talking mouths, and facial expressions / blinks. */

struct Chr;

void ffxDetailedBeginFrame(void);
void ffxDetailedBeforeCloth(struct Chr *simple);
void ffxDetailedAfterSkin(struct Chr *simple);
struct Chr *ffxDetailedDrawChr(struct Chr *simple);

#endif
