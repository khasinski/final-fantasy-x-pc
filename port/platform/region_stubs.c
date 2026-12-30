/* Fallback definitions for region-specific symbols referenced by PAL-origin
 * resident/overlay tables (port/data/ee_tables.c, port/overlays/overlay_tables.c)
 * and Korean International DMAC deferred-queue hooks when building non-PAL targets. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#ifdef FFX_TARGET_INTL
typedef struct OpDeferredQueueStub {
    int count;
    void *first;
    void *last;
    uint32_t reserved;
    uint32_t control;
    uint32_t madr;
    uint32_t tadr;
} OpDeferredQueueStub;

OpDeferredQueueStub g_OpDeferredQueue;
int g_OpDeferredProcessed;

int AddDmacHandler(int channel, int (*handler)(int), int next)
{
    (void)channel;
    (void)handler;
    (void)next;
    return 1;
}

int RemoveDmacHandler(int channel, int id)
{
    (void)channel;
    (void)id;
    return 0;
}

int EnableDmac(int channel)
{
    (void)channel;
    return 1;
}

int DisableDmac(int channel)
{
    (void)channel;
    return 1;
}

int scePrintf(const char *fmt, ...)
{
    (void)fmt;
    return 0;
}
#endif

#if defined(FFX_TARGET_USA) || defined(FFX_TARGET_JP)
uint8_t FFXGetAsiaMode(void) { return 0; }
void FFXSetAsiaMode(int mode) { (void)mode; }
int MsGetAsiaMode(void) { return 0; }
int TkGetAsiaMode(void) { return 0; }
int Native_6089_ScreenShakeKind9(void *a, void *op, void *ctx)
{
    (void)a;
    (void)op;
    (void)ctx;
    return 0;
}
void Atel_ResetTextLanguage(void) {}
int MsChrRelifeByMask(void *actor, int mask, int resetStatusEffects)
{
    (void)actor;
    (void)mask;
    (void)resetStatusEffects;
    return 0;
}
int TOBtlSearchRevNearTarget(void) { return 0; }
void *TOMakePktBtlDamageNumRGBA(void) { return NULL; }
int TkGetMessageSpeed(void) { return 0; }
void TkInitMessageSpeed(void) {}
void TkSetMessageSpeed(int speed) { (void)speed; }

int g_HddInstallResult;
int g_HddInstallStage;
uint8_t g_HddResourcePatch20[16];
void *g_TOSeqBattlePtr;
void *g_TOSeqMenuPtr;
void *g_TOSeqSysPtr;

#define DEFINE_DVD_LANG_STUBS(suffix) \
    int dvd_cd_fat_data_size_##suffix(void) { return 0; } \
    int dvd_cd_fat_sector_##suffix(void) { return 0; } \
    int dvd_cd_fat_size_##suffix(void) { return 0; } \
    int dvd_cd_fid_sector_##suffix(void) { return 0; } \
    int dvd_cd_fid_size_##suffix(void) { return 0; } \
    int dvd_cd_id_sector_##suffix(void) { return 0; } \
    int dvd_cd_id_size_##suffix(void) { return 0; } \
    int dvd_cd_modulesize_file_##suffix(void) { return 0; } \
    int dvd_cd_sizetbl_file_##suffix(void) { return 0; }

DEFINE_DVD_LANG_STUBS(english);
DEFINE_DVD_LANG_STUBS(lang0);
DEFINE_DVD_LANG_STUBS(lang2);
DEFINE_DVD_LANG_STUBS(lang3);
DEFINE_DVD_LANG_STUBS(lang4);
DEFINE_DVD_LANG_STUBS(lang5);
DEFINE_DVD_LANG_STUBS(lang6);
#endif

#ifdef FFX_TARGET_JP
/* PAL/International-only functions and data referenced by ee_tables.c / overlay_tables.c. */
int FFXGetLang(void) { return 0; }
void FFXSetLang(int lang) { (void)lang; }
int FFXGetVideoMode(void) { return 0; }
void FFXSetVideoMode(int mode) { (void)mode; }
int FFXGetHddEnable(void) { return 0; }
int Clamp0To6(int v) { return v < 0 ? 0 : (v > 6 ? 6 : v); }
const char *GetSaveProductCode(void) { return "BISLPS-25050"; }
int MenuConfig_GetEnglish(void) { return 0; }
void MenuConfig_SetEnglish(int v) { (void)v; }
int MenuItem_CompareEntries(void) { return 0; }
int MenuItem_CountGearByOwner(void) { return 0; }
void MenuItem_PackGear(void) {}
void MenuItem_SortAllGear(void) {}
void MenuItem_SortGear(void) {}
void MenuItem_SortGearByKind(void) {}
void MenuItem_SortGearByOwner(void) {}
void MenuItem_SwapEntries(void) {}
int Menu_FindByte(void) { return -1; }
int Menu_FindFlagged(void) { return -1; }
void MsBattleProcess_DebugStatus(void) {}
int MsCheckChrHold(void) { return 0; }
int MsCheckRamChrNameConvert(void) { return 0; }
void MsCueMoveSpeed(void) {}
void MsImportantInit(void) {}
void MsScreenFocusReset(void) {}
void MsSetStealGillEffect(void) {}
void MsWeaponNameInit(void) {}
int Native_711f_BtlMsgDrawAmes(void) { return 0; }
int Native_7120_BtlMsgShow(void) { return 0; }
int Native_7121_BtlMsgDrawAlbhed(void) { return 0; }
int Native_7123_ChrAttachWeapon(void) { return 0; }
int Native_7125_ChrAttachWeapon(void) { return 0; }
int Native_7126_btlSetChrNoDispose(void) { return 0; }
int Native_c05d_SetLang(void) { return 0; }
int op_battle_stream_on_get(void) { return 0; }
int SndCalcVoiceWait(void) { return 0; }
int SndGetDataSendingFlag(void) { return 0; }
int SndGetStandbyBusy(void) { return 0; }
int SndGetStreamDVDSectorCount(void) { return 0; }
void SndSetCycleMode(int mode) { (void)mode; }
int TkCalcCrc16(int size, uint8_t *data) { (void)size; (void)data; return 0; }
uint64_t TkGetGsRegisterCSR(void) { return 0; }
int TkGetLang(void) { return 0; }
int TkGetSaveConfigEnglish(void) { return 0; }
void TkInitHddEnable(void) {}
int TkMcSync(void) { return 0; }
void *TkMn2GetCommonPlateCustom(void) { return NULL; }
int TkMn2SeqGetColorCustom(void) { return 0; }
int TkMn2SeqGetNumCustom(void) { return 0; }
void TkMn2SeqGetPosCustom(void) {}
void TkMn2SeqGetRectCustom(void) {}
void TkSetLang(int lang) { (void)lang; }
void TkyiAssert(void) {}
void *TOAddPktMesFont1612(void) { return NULL; }
void *TOAddPktMesFont1612Grey(void) { return NULL; }
int TODVDFileRead(void) { return 0; }
int TODVDFileReadAuto(void) { return 0; }
int TODVDFileStartRead(void) { return 0; }
void *TOGetFFXToAlbhedTblAdrs(void) { return NULL; }
void *TOGetFontInfoInterMode(void) { return NULL; }
int TOGetFontWidth(void) { return 0; }
int TOGetFontWidthForLang(void) { return 0; }
int TOGetTextWidth(void) { return 0; }
void TOMenuMakeSaveFileName(void) {}
void TOMkpMesFont1612Grey(void) {}
void TOSwapRenewMessage(void) {}

char g_HddProductCodeSlps25050[16] = "BISLPS-25050";
char g_SceDmaCallbackMsg[16];
char g_TOAlbhedSrcFileName[16];
char g_TOMesSrcFileName[16];
#endif
