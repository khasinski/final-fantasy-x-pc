/* Runtime Quality-of-Life features, optional original bugfixes, cutscene skip, autosave, and Thunder Plains HUD state. */
#include "ffx_features.h"
#include "platform.h"
#include "host.h"
#include "common.h"
#include "game_libc.h"
#include "ffx/globals.h"
#include "ffx/chr_cmd.h"
#include "ffx/atel_actor_table.h"
#include "ffx/funcs_menu.h"
#include "ffx/funcs_battle.h"
#include "ffx/effect_overlay.h"
#include "game_libc_end.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FfxFeatures ffxFeatures;
unsigned int ffxCliFeatureMask;

volatile int ffxCutsceneSkipActive;
volatile int ffxInCutscene;
volatile int ffxPauseSkipPrompt;
volatile int ffxPauseSpriteDraw;
volatile int ffxPauseSnapStrip = -1;
volatile int ffxInThunderPlains;
volatile int ffxLightningTotal;
volatile int ffxLightningStreak;
volatile int ffxLightningBest;
volatile int ffxHudToastTicks;
char ffxHudToastText[64];
static volatile int s_QuickSaveRequested;
static volatile int s_QuickLoadRequested;
static volatile int s_SaveSphereRequested;

/* Save/load helpers from src/game/ */
int MenuSave_PackSave(SaveFile *file, SaveData *src, int slot);
int TkCalcCrc16(int size, u8 *data);
void TkMenuCopyLoadedSave(SaveData *dst, SaveFile *src);
void TkRefreshSoundMode(void);
void TkMenuUpdateAllPara(void);
void AtelSetEventJumpNoFade(int event, int entry);
int Sg_MenuSetReserve(s32 a);
PartySlot *MsGetSavePlayerPtr(int id);
void SndSepPlaySimple(int handle);
s8 MsBattleGetStatus(void);
void TkBackupEventJump(SaveData *r);
void Sg_Blur(int alpha);
extern int g_MovieMode, g_TkMenuMainActiveMask;

void ffxFeaturesSetBugfixes(int on)
{
    int v = on ? 1 : 0;

    ffxFeatures.bugfixes = v;
    ffxFeatures.fixBlastPunch = v;
    ffxFeatures.fixDeltaAttack = v;
    ffxFeatures.fixOpuVran = v;
    ffxFeatures.fixMoviePack = v;
    ffxFeatures.fixUnderwaterSfx = v;
    ffxFeatures.fixMiscBugs = v;
    ffxFeatures.fixWidescreenChr = v;
    ffxFeatures.fixFpuClamp = v;
    ffxFeatures.fixAuronPonytail = v;
    ffxFeatures.fixHiddenWeapon = v;
    ffxFeatures.fixSeymourWedding = v;
    ffxFeatures.fixKimahriPoint = v;
    ffxFeatures.fixKimahriHair = v;
}

int ffxFeaturesParseEncounters(const char *text)
{
    if (!strcmp(text, "normal")) {
        return FFX_ENCOUNTERS_NORMAL;
    }
    if (!strcmp(text, "none") || !strcmp(text, "off")) {
        return FFX_ENCOUNTERS_NONE;
    }
    if (!strcmp(text, "more") || !strcmp(text, "high") || !strcmp(text, "3x")) {
        return FFX_ENCOUNTERS_MORE;
    }
    return -1;
}

void ffxCutsceneSkipToggle(void)
{
    if (!ffxFeatures.cutsceneSkip) {
        ffxCutsceneSkipActive = 0;
        return;
    }
    ffxCutsceneSkipActive = !ffxCutsceneSkipActive;
    ffxLog("cutscene skip: %s", ffxCutsceneSkipActive ? "active" : "stopped");
}

void ffxCutsceneSkipStop(void)
{
    if (ffxCutsceneSkipActive) {
        ffxCutsceneSkipActive = 0;
        ffxLog("cutscene skip: stopped");
    }
}

void ffxCutsceneSkipUpdate(int eventId, int inBattle, int inMenu, int playerControlled)
{
    static int s_WasActive = 0;
    static int s_LastEvent = -1;

    ffxInCutscene = (eventId > 0 && !inBattle && !inMenu && !playerControlled) ? 1 : 0;
    if (!ffxFeatures.cutsceneSkip) {
        ffxCutsceneSkipActive = 0;
    } else if (ffxCutsceneSkipActive) {
        if (s_LastEvent >= 0 && eventId != s_LastEvent) {
            Sg_Blur(0);
        }
        if (inBattle || inMenu || playerControlled) {
            ffxCutsceneSkipActive = 0;
            ffxLog("cutscene skip: finished");
        }
    }
    if (s_WasActive && !ffxCutsceneSkipActive) {
        AtelCloseUnwaitedSubtitles();
        if (playerControlled) {
            Sg_Blur(0);
        }
    }
    s_WasActive = ffxCutsceneSkipActive;
    s_LastEvent = eventId;
}

static int writeBackupSave(const char *filename, SaveData *save, int slot, char *finalPath, size_t finalSize)
{
    static SaveFile packed;
    char tmpPath[1088];
    FILE *f;
    size_t written;

    if ((size_t)snprintf(finalPath, finalSize, "%s/%s", ffxOptions.card, filename) >= finalSize ||
        (size_t)snprintf(tmpPath, sizeof(tmpPath), "%s/%s.tmp", ffxOptions.card, filename) >= sizeof(tmpPath)) {
        return -1;
    }
    MenuSave_PackSave(&packed, save, slot);
    f = fopen(tmpPath, "wb");
    if (!f) {
        return -1;
    }
    written = fwrite(&packed, 1, sizeof(packed), f);
    if (fclose(f) == 0 && written == sizeof(packed)) {
#ifdef _WIN32
        hostRemove(finalPath);
#endif
        if (rename(tmpPath, finalPath) == 0) {
            return 0;
        }
    }
    hostRemove(tmpPath);
    return -1;
}

void ffxHudToast(const char *text)
{
    snprintf(ffxHudToastText, sizeof(ffxHudToastText), "%s", text);
    ffxHudToastTicks = 150;
}

static void showHudToast(const char *text)
{
    ffxHudToast(text);
}

static int isBootOrTitleEvent(int eventId, int mapId)
{
    return eventId <= 0 || eventId == 23 || eventId == 348 || eventId == 349 ||
           mapId <= 0 || mapId == 692 || mapId == 0xFFFF;
}

/* Write an atomic backup save into <card>/autosave.bin on major map/event transitions
 * or every 5 minutes of active field play. Kept separate from PS2 save slots. */
void ffxAutosaveUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu)
{
    static int lastEvent = -1, lastMap = -1;
    static s32 lastPlaySeconds = -1;
    SaveData *save;
    char finalPath[1088];
    int mapChanged, periodicDue;

    if (!ffxFeatures.autosave || !ffxOptions.card) {
        return;
    }
    /* Ignore title/boot/logo screens (events 0, 23, 348, 349 / map 692), battles, movies, and menus. */
    if (isBootOrTitleEvent(eventId, mapId) || inBattle || inMovie || inMenu) {
        return;
    }
    save = TkGetSaveEventAddress();
    if (!save || save->playSeconds <= 0) {
        return;
    }
    mapChanged = (eventId != lastEvent || mapId != lastMap);
    periodicDue = (lastPlaySeconds >= 0 && (save->playSeconds - lastPlaySeconds) >= 300);
    if (!mapChanged && !periodicDue) {
        return;
    }
    lastEvent = eventId;
    lastMap = mapId;
    lastPlaySeconds = save->playSeconds;
    if (writeBackupSave("autosave.bin", save, 99, finalPath, sizeof(finalPath)) == 0) {
        ffxLog("autosave (%s): event %d, map %d -> %s",
               mapChanged ? "transition" : "5m timer", eventId, mapId, finalPath);
    }
}

void ffxSaveSphereRequest(void)
{
    s_SaveSphereRequested = 1;
}

/* Process an F10 Save Sphere Anywhere request on the game thread:
 * fully restores all 18 party slots (HP, MP, KO recovery), plays the Save Sphere
 * chime, and opens the native in-game Save menu. */
void ffxSaveSphereUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu)
{
    int i;

    if (!s_SaveSphereRequested) {
        return;
    }
    s_SaveSphereRequested = 0;
    if (isBootOrTitleEvent(eventId, mapId) || inBattle || inMovie || inMenu || !g_TkSceneActive) {
        ffxLog("save sphere: unavailable here (event %d, map %d)", eventId, mapId);
        showHudToast("SAVE SPHERE UNAVAILABLE");
        return;
    }
    for (i = 0; i < 18; i++) {
        PartySlot *p = MsGetSavePlayerPtr(i);
        if (!p) {
            continue;
        }
        p->recoveryBattles = 0;
        if (p->hp < p->maxHp) {
            p->hp = p->maxHp;
        }
        if (p->mp < p->maxMp) {
            p->mp = p->maxMp;
        }
    }
    {
        SaveData *save = TkGetSaveEventAddress();
        if (save) {
            save->resume.eventId = (u16)eventId;
            save->resume.entry = save->location.entry;
            TkBackupEventJump(save);
        }
    }
    SndSepPlaySimple(0x80000032);
    Sg_MenuSetReserve(0x200000);
    ffxLog("save sphere: healed party & opened Save menu (event %d, map %d)", eventId, mapId);
    showHudToast("PARTY HEALED - SAVE SPHERE");
}

void ffxAutoBattleToggle(void)
{
    ffxFeatures.autoBattle = !ffxFeatures.autoBattle;
    ffxLog("auto-battle: %s", ffxFeatures.autoBattle ? "ON" : "OFF");
    showHudToast(ffxFeatures.autoBattle ? "AUTO-BATTLE: ON" : "AUTO-BATTLE: OFF");
}

void ffxQuickSaveRequest(void)
{
    s_QuickSaveRequested = 1;
}

/* Process an F6 Quick Save request on the game thread, writing <card>/quicksave.bin. */
void ffxQuickSaveUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu)
{
    SaveData *save;
    char finalPath[1088];

    if (ffxHudToastTicks > 0) {
        ffxHudToastTicks--;
    }
    if (!s_QuickSaveRequested) {
        return;
    }
    s_QuickSaveRequested = 0;
    if (!ffxOptions.card) {
        ffxLog("quicksave: no memory card active");
        showHudToast("QUICKSAVE: NO CARD");
        return;
    }
    if (isBootOrTitleEvent(eventId, mapId) || inBattle || inMovie || inMenu) {
        ffxLog("quicksave: unavailable here (event %d, map %d)", eventId, mapId);
        showHudToast("QUICKSAVE UNAVAILABLE");
        return;
    }
    save = TkGetSaveEventAddress();
    if (!save || save->playSeconds <= 0) {
        ffxLog("quicksave: no active save data");
        showHudToast("QUICKSAVE UNAVAILABLE");
        return;
    }
    if (writeBackupSave("quicksave.bin", save, 98, finalPath, sizeof(finalPath)) == 0) {
        ffxLog("quicksave: event %d, map %d -> %s", eventId, mapId, finalPath);
        showHudToast("QUICKSAVED");
    } else {
        ffxLog("quicksave: failed to write %s", finalPath);
        showHudToast("QUICKSAVE FAILED");
    }
}

void ffxQuickLoadRequest(void)
{
    s_QuickLoadRequested = 1;
}

/* Process an F9 Quick Load request on the main game thread (from sceGsSwapDBuffDc).
 * Validates <card>/quicksave.bin, copies it into SaveData, and jumps safely to its event. */
void ffxQuickLoadUpdate(void)
{
    static SaveFile packed;
    char path[1088];
    FILE *f;
    size_t nread;
    SaveData *save;
    u16 savedCrc, calcCrc;
    int eventId, entry;

    if (!s_QuickLoadRequested) {
        return;
    }
    s_QuickLoadRequested = 0;
    if (!ffxOptions.card) {
        ffxLog("quickload: no memory card active");
        showHudToast("QUICKLOAD: NO CARD");
        return;
    }
    if ((size_t)snprintf(path, sizeof(path), "%s/quicksave.bin", ffxOptions.card) >= sizeof(path)) {
        showHudToast("QUICKLOAD FAILED");
        return;
    }
    f = fopen(path, "rb");
    if (!f) {
        ffxLog("quickload: %s not found", path);
        showHudToast("NO QUICKSAVE FOUND");
        return;
    }
    nread = fread(&packed, 1, sizeof(packed), f);
    fclose(f);
    if (nread != sizeof(packed)) {
        ffxLog("quickload: %s truncated (%zu of %zu bytes)", path, nread, sizeof(packed));
        showHudToast("QUICKSAVE CORRUPT");
        return;
    }
    savedCrc = packed.body.checksum;
    packed.body.checksum = 0;
    calcCrc = (u16)TkCalcCrc16(sizeof(SaveData), (u8 *)&packed.body);
    packed.body.checksum = savedCrc;
    if (packed.summary.checksum == 0 || calcCrc != packed.summary.checksum || savedCrc != packed.summary.checksum) {
        ffxLog("quickload: CRC mismatch in %s", path);
        showHudToast("QUICKSAVE CORRUPT");
        return;
    }
    eventId = packed.body.location.eventId;
    entry = packed.body.location.entry;
    if (isBootOrTitleEvent(eventId, packed.body.location.map)) {
        ffxLog("quickload: invalid event %d in %s", eventId, path);
        showHudToast("QUICKSAVE CORRUPT");
        return;
    }
    if (!g_TkSceneActive || g_TkEventJumpRequest || MsBattleGetStatus() != 0 ||
        g_MovieMode != 0 || g_TkMenuMainActiveMask != 0 ||
        MsEventEffectGetStat() != EFFECT_STATE_IDLE || /* the game stops when an event is left with its effect loaded */
        !g_AtelCurCtrlWork || !(g_AtelCurCtrlWork->flags.w & 0x80)) {
        ffxLog("quickload: unavailable here");
        showHudToast("QUICKLOAD UNAVAILABLE");
        return;
    }
    save = TkGetSaveEventAddress();
    if (!save) {
        showHudToast("QUICKLOAD UNAVAILABLE");
        return;
    }
    ffxCutsceneSkipStop();
    TkMenuCopyLoadedSave(save, &packed);
    TkRefreshSoundMode();
    TkMenuUpdateAllPara();
    AtelSetEventJumpNoFade(eventId, entry);
    ffxLog("quickload: event %d, map %d <- %s", eventId, packed.body.location.map, path);
    showHudToast("QUICKLOADING...");
}

/* Thunder Plains outdoor lightning events: 140 (South, map 300) and 162 (North, map 303).
 * ATEL save variables at eventVars.bytes[0x210..0x215] (SaveData + 0x3FC..0x401) hold
 * u16 total strikes (0x210), u16 total dodges (0x212), and u16 best consecutive dodges (0x214).
 * Event 140/162 increments strikes at the start of the flash and increments dodges ~12 frames
 * later if the player timed the button press; track a pending bolt so the streak is not reset
 * before the dodge window closes. */
void ffxLightningUpdate(int eventId)
{
    static int s_PrevStrikes = -1;
    static int s_PrevDodges = -1;
    static int s_PendingBolt = 0;
    static int s_PendingTicks = 0;
    const SaveData *save;
    int inPlains = (eventId == 140 || eventId == 162);
    int strikes, dodges, best;

    ffxInThunderPlains = inPlains;
    if (!inPlains) {
        ffxLightningStreak = 0;
        s_PrevStrikes = -1;
        s_PrevDodges = -1;
        s_PendingBolt = 0;
        s_PendingTicks = 0;
        return;
    }
    if (!ffxFeatures.lightningHud) {
        return;
    }
    save = TkGetSaveEventAddress();
    if (!save) {
        return;
    }
    strikes = (int)(save->eventVars.bytes[0x210] | ((unsigned int)save->eventVars.bytes[0x211] << 8));
    dodges = (int)(save->eventVars.bytes[0x212] | ((unsigned int)save->eventVars.bytes[0x213] << 8));
    best = (int)(save->eventVars.bytes[0x214] | ((unsigned int)save->eventVars.bytes[0x215] << 8));
    if (s_PrevStrikes >= 0) {
        int dStrikes = strikes - s_PrevStrikes;
        int dDodges = dodges - s_PrevDodges;
        if (dStrikes < 0 || dDodges < 0) {
            ffxLightningStreak = 0;
            s_PendingBolt = 0;
            s_PendingTicks = 0;
        } else {
            if (dStrikes > 0) {
                if (s_PendingBolt) {
                    ffxLightningStreak = 0;
                }
                s_PendingBolt = 1;
                s_PendingTicks = 0;
            }
            if (dDodges > 0) {
                ffxLightningStreak += dDodges;
                s_PendingBolt = 0;
                s_PendingTicks = 0;
            } else if (s_PendingBolt) {
                s_PendingTicks++;
                if (s_PendingTicks > 45) {
                    ffxLightningStreak = 0;
                    s_PendingBolt = 0;
                    s_PendingTicks = 0;
                }
            }
        }
    }
    s_PrevStrikes = strikes;
    s_PrevDodges = dodges;
    ffxLightningTotal = dodges;
    ffxLightningBest = best;
}

int sa_decode(void *dst, u8 *p);

/* Read low-poly (c001-c008) system motion tables directly from the ISO on the host heap
 * without touching PS2 memory or g_CdSys channels (which assert if a voice is in standby). */
int ffxHiPolyLoadSysMotions(unsigned int sector, unsigned int storedBytes, int compressed, const signed char tblIndex[8], unsigned int out[8][128])
{
    u32 sectors, fileBytes, g;
    u8 *raw, *decoded = NULL, *data;
    const ParamTbl *arc;

    if (storedBytes < sizeof(ParamTbl) || storedBytes > 4 * 1024 * 1024) {
        return -1;
    }
    sectors = (storedBytes + DISC_SECTOR - 1) / DISC_SECTOR;
    raw = malloc((size_t)sectors * DISC_SECTOR);
    if (!raw) {
        return -1;
    }
    if (ffxDiscRead(sector, sectors, raw) != 0) {
        free(raw);
        return -1;
    }
    if (compressed) {
        fileBytes = (u32)raw[1] | ((u32)raw[2] << 8) | ((u32)raw[3] << 16) | ((u32)raw[4] << 24);
        if (fileBytes < sizeof(ParamTbl) || fileBytes > 4 * 1024 * 1024) {
            free(raw);
            return -1;
        }
        decoded = malloc((size_t)fileBytes + 256);
        if (!decoded) {
            free(raw);
            return -1;
        }
        if (raw[0] == 0) {
            if (fileBytes > (size_t)sectors * DISC_SECTOR - 5) {
                free(decoded);
                free(raw);
                return -1;
            }
            memcpy(decoded, raw + 5, fileBytes);
        } else {
            sa_decode(decoded, raw);
        }
        data = decoded;
    } else {
        fileBytes = storedBytes;
        data = raw;
    }
    arc = (const ParamTbl *)data;
    for (g = 0; g < 8; g++) {
        int entryIdx = tblIndex[g];
        if (entryIdx >= 0 && (u32)entryIdx < arc->count &&
            offsetof(ParamTbl, entries) + ((size_t)entryIdx + 1) * sizeof(arc->entries[0]) <= fileBytes) {
            u32 addr = arc->entries[entryIdx].address;
            if (addr != 0 && addr >= arc->base) {
                u32 off = addr - arc->base;
                if (off < fileBytes) {
                    u32 count = (fileBytes - off) / 4;
                    const u32 *src = (const u32 *)(data + off);
                    u32 k;
                    if (count > 128) count = 128;
                    for (k = 0; k < count; k++) {
                        out[g][k] = src[k];
                    }
                }
            }
        }
    }
    free(decoded);
    free(raw);
    return 0;
}
