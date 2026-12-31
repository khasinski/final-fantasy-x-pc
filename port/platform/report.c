/* What the game is doing, for the log and the smoke test. */
#include "platform.h"
#include "crash_report.h"
#include "ffx_features.h"
#include "common.h"
#include "game_libc.h"
#include "ffx/menu_queue.h"
#include "ffx/funcs_menu.h"
#include "ffx/chr_cmd.h"
#include "ffx/atel_chr_cmd.h"
#include "ffx/atel_actor_table.h"
#include "ffx/host_hooks.h"
#include "game_libc_end.h"
#include "ee_hw.h"
#include "../sound/iop.h"
#include "checksum.h"

enum { MESSAGE_WINDOWS = 8, TEXT_BYTES = 160 };

s8 MsBattleGetStatus(void);
extern int g_MovieMode, g_TkMenuMainMode, g_TkMenuMainActiveMask;

/* The game's text code: letters, digits and punctuation only; everything else is a dot */
static void decode(char *out, const u8 *text)
{
    int i;

    for (i = 0; i < TEXT_BYTES - 1 && text[i]; i++) {
        u8 c = text[i];

        out[i] = c == 3 ? '/' : c >= 0x30 && c <= 0x39 ? c : c >= 0x3A && c <= 0x49 ? c - 0x1A :
                 c >= 0x4A && c <= 0x4F ? c - 0x10 : c >= 0x50 && c <= 0x89 ? c - 0xF : '.';
    }
    out[i] = 0;
}

static void change(const char *name, int *old, int now)
{
    if (*old != now) {
        ffxLog("%s: %d", name, now);
        *old = now;
    }
}

/* Each header points to the next block and back. A write past the end of a block destroys the header behind it. */
static void checkHeap(void)
{
    static u32 last;
    const MemBlk *b = g_SgMemHeaps[0].first, *next;
    int found = b == 0;

    for (; b && (next = b->end) != 0; b = next) {
        /* the links back may be old: Sg_MemCache_SlideNextFree leaves them to Sg_MemRelinkHeap0 */
        if (next <= b || next > g_SgMemHeaps[0].last) {
            ffxFatal("the heap is broken behind the block at %p (user %p, kind %d, allocated at %X, size 0x%X); it was good at vertical blank %u",
                     (const void *)b, (const void *)(b + 1), b->kind, b->pc << 2, (u32)((const u8 *)next - (const u8 *)b), last);
        }
    }
    for (b = g_SgMemHeaps[0].first; b && !found; b = b->end) {
        found = b == g_SgMemHeaps[0].free_min;
    }
    if (!found) {
        ffxFatal("the heap's first free block, %p, is no block; it was good at vertical blank %u", (const void *)g_SgMemHeaps[0].free_min, last);
    }
    last = ffxVsyncCount;
}

void ffxHostHeapError(const void *block, const char *message)
{
    ffxLog("the game's heap reports an error for the block at %p: %s", block, message);
}

/* In a battle: who loses or wins hit points, and who acts */
static void watchBattle(void)
{
    enum { FIGHTERS = 31 };
    static s32 hp[FIGHTERS];
    static s8 effect[FIGHTERS];
    int i;

    for (i = 0; i < FIGHTERS && MsGetChrTop() != 0; i++) {
        const BtlChr *c = MsGetChr(i);

        if (c->chr && c->params.currentHp != hp[i]) {
            ffxLog("fighter %d: %d of %d HP", i, c->params.currentHp, c->params.maxHp);
        }
        hp[i] = c->params.currentHp;
        if (c->chr && c->effectState != effect[i] && c->effectState == 1) {
            ffxLog("fighter %d: command %X", i, c->currentCommandId);
        }
        effect[i] = c->effectState;
    }
}

/* Raw EE and scratchpad bytes include native pointers. Report those
 * separately from the pointer-free game state and the sound machine. */
static void reportMemory(const SaveData *save)
{
    extern s32 g_MsRandState[], g_MsRndSeed, g_MsRndSeedClock;

    u32 positions = 0, player[3] = {0};

    for (u32 i = 0; g_ChrPool && i < (u32)g_ChrPoolCount; i++) {
        const Chr *c = &g_ChrPool[i];
        if (c->active) {
            float xyz[] = { c->position.x, c->position.y, c->position.z };
            positions = (positions ^ c->id) * 16777619u;
            positions = (positions ^ ffxChecksum(xyz, sizeof(xyz))) * 16777619u;
            if (c == Sg_GetPlayer())
                memcpy(player, xyz, sizeof(player));
        }
    }
    ffxLog("state save=%08x rng=%08x seeds=%08x,%08x iop=%08x io=%08x spu=%08x regs=%08x positions=%08x player=%08x,%08x,%08x ee=%08x scratch=%08x",
           ffxChecksum(save, sizeof(*save)), ffxChecksum(g_MsRandState, 68 * sizeof(s32)),
           (u32)g_MsRndSeed, (u32)g_MsRndSeedClock, ffxChecksum(iopRam, sizeof(iopRam)),
           iopIoChecksum(), spuMemoryChecksum(), spuRegisterChecksum(),
           positions, player[0], player[1], player[2],
           ffxChecksum(ffxImage, FFX_IMAGE_SIZE), ffxChecksum(ffxScratchpad, FFX_SCRATCHPAD_SIZE));
}

void ffxWatchGame(void)
{
    static int event = -1, map = -1, battle, movie, menu = -1;
    static const u8 *shown[MESSAGE_WINDOWS];
    static u8 first[MESSAGE_WINDOWS];
    const SaveData *save = TkGetSaveEventAddress();
    int i;

    if (ffxOptions.checkHeap) {
        checkHeap();
    }
    if (ffxOptions.stateEvery && (ffxVsyncCount == 1 || ffxVsyncCount % ffxOptions.stateEvery == 0)) {
        reportMemory(save);
    }
    change("event", &event, save->location.eventId);
    change("map", &map, save->location.map);
    change("battle status", &battle, MsBattleGetStatus());
    if (battle == 1) {
        watchBattle();
    }
    change("movie mode", &movie, g_MovieMode);
    change("menu mode", &menu, g_TkMenuMainMode);
    {
        extern int MsCameraGetNum(int);
        int inMenu = g_TkMenuMainActiveMask != 0;
        int playerControlled = (movie == 0 && Sg_GetPlayer() != 0 &&
                                (!g_AtelCurCtrlWork ||
                                 (g_AtelCurCtrlWork->flags.u & (ATEL_CTRL_HYOUKA_MENU | ATEL_CTRL_BLITZ_MAP)) != 0 ||
                                 MsCameraGetNum(0) == 1));

        ffxCrashEventId = save->location.eventId;
        ffxCrashMapId = save->location.map;
        ffxCrashBattleStatus = battle;
        ffxCrashMovieMode = movie;
        ffxCrashMenuMode = inMenu ? g_TkMenuMainMode : 0;
        ffxCutsceneSkipUpdate(save->location.eventId, battle == 1, inMenu, playerControlled);
        ffxAutosaveUpdate(save->location.eventId, save->location.map, battle == 1, movie != 0, inMenu);
        ffxQuickSaveUpdate(save->location.eventId, save->location.map, battle == 1, movie != 0, inMenu);
        ffxSaveSphereUpdate(save->location.eventId, save->location.map, battle == 1, movie != 0, inMenu);
    }
    ffxLightningUpdate(save->location.eventId);
    for (i = 0; i < MESSAGE_WINDOWS; i++) {
        const MessageWindowSet *w = g_TOMessageWindows[i];
#ifdef FFX_MSG_LEGACY
        const u8 *text = w && w->active && w->message ? w->message->pageStart : 0;
#else
        const u8 *text = w && w->active && w->message ? w->message->messageStart : 0;
#endif

        if (text != shown[i] || (text && *text != first[i])) {
            shown[i] = text;
            if (text) {
                char line[TEXT_BYTES];

                first[i] = *text;
                decode(line, text);
                ffxLog("message window %d: %s", i, line);
            }
        }
    }
}

/* The event scripts call a function again every frame until it says "done". The report names those functions. */
typedef struct ScriptWait {
    const void *actor;
    u32 function, vsync;
} ScriptWait;

static ScriptWait s_Waits[32];

void ffxNoteScriptWait(unsigned int function, const void *actor)
{
    enum { HALT = 0x5F };
    ScriptWait *w = s_Waits, *oldest = s_Waits;

    if (function == HALT) {
        return;
    }
    for (; w < s_Waits + sizeof(s_Waits) / sizeof(s_Waits[0]); w++) {
        if (w->actor == actor) {
            oldest = w;
            break;
        }
        if (w->vsync < oldest->vsync) {
            oldest = w;
        }
    }
    oldest->actor = actor;
    oldest->function = function;
    oldest->vsync = ffxVsyncCount;
}

void ffxReport(void)
{
    u32 i;
    const SaveData *save = TkGetSaveEventAddress();

    ffxLog("frames %u, vertical blanks %u", ffxFrameCount, ffxVsyncCount);
    if (save) {
        ffxLog("event %d, map %d, battle status %d, movie mode %d", save->location.eventId, save->location.map,
               MsBattleGetStatus(), g_MovieMode);
    }
    for (i = 0; g_ChrPool && i < (u32)g_ChrPoolCount; i++) {
        const Chr *c = &g_ChrPool[i];

        if (c->active) {
            ffxLog("%s %d at %.1f %.1f %.1f, motion %X", c == Sg_GetPlayer() ? "player: character" : "character", c->id,
                   c->position.x, c->position.y, c->position.z, c->vm.sequence);
        }
    }
    for (i = 0; i < sizeof(s_Waits) / sizeof(s_Waits[0]); i++) {
        if (s_Waits[i].vsync + 4 >= ffxVsyncCount) {
            ffxLog("an event script waits in function %04x", s_Waits[i].function);
        }
    }
    ffxKernelDump();
}
