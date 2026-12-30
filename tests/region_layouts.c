/* Compile-time and runtime checks for multi-region struct layouts against final-fantasy-x-decomp TARGETS.md. */
#include <stddef.h>
#include "ffx/types.h"
#define FFX_GLOBALS_H
#define FFX_FUNCS_H
#define vsprintf ffx_game_vsprintf
#include "ffx/menu_caption.h"
#undef vsprintf
#include <stdio.h>

static int s_Failed;

#define CHECK_EQ(expr, expected) do { \
    size_t got_ = (size_t)(expr); \
    size_t want_ = (size_t)(expected); \
    if (got_ != want_) { \
        fprintf(stderr, "FAIL %s:%d: %s = 0x%zx (%zu), expected 0x%zx (%zu)\n", \
                __FILE__, __LINE__, #expr, got_, got_, want_, want_); \
        s_Failed++; \
    } \
} while (0)

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        s_Failed++; \
    } \
} while (0)

static const char *activeTargetName(void)
{
#if defined(FFX_TARGET_USA)
    return "usa";
#elif defined(FFX_TARGET_JP)
    return "jp";
#elif defined(FFX_TARGET_JP_INTL)
    return "jp-intl";
#elif defined(FFX_TARGET_INTL)
    return "intl";
#else
    return "pal";
#endif
}

static void testBattleLayouts(void)
{
#if defined(FFX_BTL_EARLY)
    /* JP / early layout */
    CHECK_EQ(BTL_NAME_SIZE, 20);
    CHECK_EQ(sizeof(BattleChrParams), 0x1A8);
    CHECK_EQ(offsetof(BattleChrParams, flags250), 0x14);
    CHECK_EQ(offsetof(BattleChrParams, equipmentIds), 0x16);
    CHECK_EQ(offsetof(BattleChrParams, currentHp), 0x54);
    CHECK_EQ(offsetof(BattleChrParams, overdriveMode), 0x3F);
    CHECK_EQ(offsetof(BattleChrParams, recoveryBattles), 0x15C);
    CHECK_EQ(sizeof(BtlDamageSlot), 0x2D0);
    CHECK_EQ(sizeof(BattleMessage), 8);
    CHECK_EQ(sizeof(((BtlChr *)0)->monsterData), 1 * sizeof(void *));
#ifdef FFX_TARGET_JP
    /* JP lacks bribeGil in BattleChrParams and motionRequestOn in BtlChr */
    CHECK_EQ(offsetof(BattleChrParams, regenDamageFlag), 0x188);
    CHECK_EQ(offsetof(BtlChr, packetPending) - offsetof(BtlChr, motionReady), 1);
#else
    CHECK_EQ(offsetof(BattleChrParams, regenDamageFlag), 0x18C);
    CHECK_EQ(offsetof(BtlChr, packetPending) - offsetof(BtlChr, motionReady), 2);
#endif
    /* Stat 337 (regenDamageFlag) lives inside BattleChrParams */
    {
        BtlChr c;
        CHECK((u8 *)&BTL_REGEN_DAMAGE_FLAG(&c) == (u8 *)&c.params.regenDamageFlag);
    }
#elif defined(FFX_BTL_US)
    /* USA / NTSC-U layout */
    CHECK_EQ(BTL_NAME_SIZE, 20);
    CHECK_EQ(sizeof(BattleChrParams), 0x1E4);
    CHECK_EQ(offsetof(BattleChrParams, flags250), 0x3C);
    CHECK_EQ(offsetof(BattleChrParams, equipmentIds), 0x3E);
    CHECK_EQ(offsetof(BattleChrParams, currentHp), 0x7C);
    CHECK_EQ(offsetof(BattleChrParams, overdriveMode), 0x67);
    CHECK_EQ(offsetof(BattleChrParams, recoveryBattles), 0x184);
    CHECK_EQ(offsetof(BattleChrParams, regenDamageFlag), 0x1BC);
    CHECK_EQ(sizeof(BtlDamageSlot), 0x2D8);
    CHECK_EQ(sizeof(BattleMessage), 8);
    CHECK_EQ(sizeof(((BtlChr *)0)->monsterData), 2 * sizeof(void *));
    CHECK_EQ(offsetof(BtlChr, packetPending) - offsetof(BtlChr, motionReady), 2);
    {
        BtlChr c;
        CHECK((u8 *)&BTL_REGEN_DAMAGE_FLAG(&c) == (u8 *)&c.params.regenDamageFlag);
    }
#else
    /* PAL / JP-Intl / Korea Intl layout */
    CHECK_EQ(BTL_NAME_SIZE, 40);
    CHECK_EQ(sizeof(BattleChrParams), 0x1EC);
    CHECK_EQ(offsetof(BattleChrParams, flags250), 0x50);
    CHECK_EQ(offsetof(BattleChrParams, equipmentIds), 0x52);
    CHECK_EQ(offsetof(BattleChrParams, currentHp), 0x90);
    CHECK_EQ(offsetof(BattleChrParams, overdriveMode), 0x7B);
    CHECK_EQ(offsetof(BattleChrParams, recoveryBattles), 0x198);
    CHECK_EQ(sizeof(BtlDamageSlot), 0x2D8);
    CHECK_EQ(sizeof(BattleMessage), 12);
    CHECK_EQ(sizeof(((BtlChr *)0)->monsterData), 2 * sizeof(void *));
    CHECK_EQ(offsetof(BtlChr, packetPending) - offsetof(BtlChr, motionReady), 2);
    {
        BtlChr c;
        CHECK((u8 *)&BTL_REGEN_DAMAGE_FLAG(&c) == (u8 *)&c.regenDamageFlag);
    }
#endif

    /* GameState battleMapNo / messages.count offsets (pointer-free prefix before messages? verify delta) */
#ifdef FFX_BTL_LEGACY
    CHECK_EQ(sizeof(MsShakeParam), 0x0C);
    CHECK_EQ(sizeof(MsScreen), 0x190);
    /* Tail of MsCameraTrack from shake[3] + pad is 0x30 bytes (0x5E0 - 0x5B0) */
    CHECK_EQ(sizeof(MsCameraTrack) - offsetof(MsCameraTrack, shake), 0x30);
    if (sizeof(void *) == 4) {
        CHECK_EQ(sizeof(MsCameraTrack), 0x5E0);
        CHECK_EQ(sizeof(MsCameraState), 0xD20);
        CHECK_EQ(offsetof(MsCameraState, slot), 0xBF0);
    }
#else
    CHECK_EQ(sizeof(MsShakeParam), 0x24);
    CHECK_EQ(sizeof(MsScreen), 0x1C0);
    /* Tail of MsCameraTrack from shake[3] + pad is 0x70 bytes (0x620 - 0x5B0) */
    CHECK_EQ(sizeof(MsCameraTrack) - offsetof(MsCameraTrack, shake), 0x70);
    if (sizeof(void *) == 4) {
        CHECK_EQ(sizeof(MsCameraTrack), 0x620);
        CHECK_EQ(sizeof(MsCameraState), 0xDA0);
        CHECK_EQ(offsetof(MsCameraState, slot), 0xC70);
    }
#endif
}

static void testControllerAndAtelLayouts(void)
{
#ifdef FFX_TARGET_JP
    CHECK_EQ(sizeof(TkControlerHist), 28);
    CHECK_EQ(sizeof(TkControler), 168);
    CHECK_EQ(offsetof(TkControler, head), 139);
    CHECK_EQ(offsetof(TkControler, state), 142);
    CHECK_EQ(offsetof(TkControler, actAlign), 152);
    CHECK_EQ(offsetof(EvGameState, rumbleBank) - offsetof(EvGameState, messages), sizeof(void *));
#else
    CHECK_EQ(sizeof(TkControlerHist), 32);
    CHECK_EQ(sizeof(TkControler), 192);
    CHECK_EQ(offsetof(TkControler, head), 156);
    CHECK_EQ(offsetof(TkControler, state), 159);
    CHECK_EQ(offsetof(TkControler, actAlign), 176);
    CHECK_EQ(offsetof(EvGameState, rumbleBank) - offsetof(EvGameState, messages), 2 * sizeof(void *) + 8);
#endif

#ifdef FFX_ATEL_SHORT_WINDOW
    CHECK_EQ(offsetof(AtelMessageWindow, initialValue) + sizeof(int),
             sizeof(void *) == 4 ? 40 : 48);
    CHECK_EQ(sizeof(AtelMessageWindow), sizeof(void *) == 4 ? 40 : 48);
#else
    CHECK_EQ(offsetof(AtelMessageWindow, extraTypeFlags) + sizeof(int),
             sizeof(void *) == 4 ? 44 : 52);
    CHECK_EQ(sizeof(AtelMessageWindow), sizeof(void *) == 4 ? 44 : 56);
#endif
}

static void testMessageAndGlyphLayouts(void)
{
#if defined(FFX_MSG_EARLY)
    CHECK_EQ(offsetof(TOMsgWindow, state), 0x1C);
    CHECK_EQ(sizeof(TOGlyphInfo), 16);
    CHECK_EQ(offsetof(TOGlyphInfo, clut), 3);
    CHECK_EQ(offsetof(TOGlyphInfo, u0), 4);
    CHECK_EQ(offsetof(TOGlyphInfo, width), 12);
    CHECK_EQ(offsetof(TOGlyphInfo, offsetY), 14);
    CHECK_EQ(offsetof(TOGlyphInfo, marks), 15);
    CHECK_EQ(sizeof(((CtbWindowEntry *)0)->displayedCtb), 2);
#elif defined(FFX_MSG_US)
    CHECK_EQ(offsetof(TOMsgWindow, state), 0x22);
    CHECK_EQ(sizeof(TOGlyphInfo), 32);
    CHECK_EQ(offsetof(TOGlyphInfo, clut), 4);
    CHECK_EQ(offsetof(TOGlyphInfo, u0), 6);
    CHECK_EQ(offsetof(TOGlyphInfo, width), 16);
    CHECK_EQ(offsetof(TOGlyphInfo, offsetY), 14);
    CHECK_EQ(offsetof(TOGlyphInfo, marks), 22);
    CHECK_EQ(sizeof(((CtbWindowEntry *)0)->displayedCtb), 2);
#else
    CHECK_EQ(offsetof(TOMsgWindow, state), 0x2C);
    CHECK_EQ(sizeof(TOGlyphInfo), 32);
    CHECK_EQ(offsetof(TOGlyphInfo, clut), 4);
    CHECK_EQ(offsetof(TOGlyphInfo, u0), 6);
    CHECK_EQ(offsetof(TOGlyphInfo, width), 16);
    CHECK_EQ(offsetof(TOGlyphInfo, offsetY), 14);
    CHECK_EQ(offsetof(TOGlyphInfo, marks), 22);
    CHECK_EQ(sizeof(((CtbWindowEntry *)0)->displayedCtb), 4);
#endif
}

static void testSphereGridLayouts(void)
{
#ifdef FFX_ABM_FOUR_LINKS
    CHECK_EQ(ABM_MAX_LINKS, 4);
#else
    CHECK_EQ(ABM_MAX_LINKS, 5);
#endif

#ifdef FFX_ABM_123_ICONS
    CHECK_EQ(ABM_ICON_COUNT, 123);
#else
    CHECK_EQ(ABM_ICON_COUNT, 130);
#endif

    CHECK_EQ(sizeof(((AbmWork *)0)->icons), ABM_ICON_COUNT * sizeof(AbmNodeIcon));
    CHECK_EQ(offsetof(AbmGridPoint, nodeIndex) - offsetof(AbmGridPoint, radius), 8);
    CHECK_EQ(offsetof(AbmGridPoint, placement) - offsetof(AbmGridPoint, nodeIndex), 10);

#ifdef FFX_ABM_FIXED_TAGS
    CHECK_EQ(offsetof(AbmGridPoint, radius) - offsetof(AbmGridPoint, labelShape), sizeof(void *));
#else
    CHECK_EQ(offsetof(AbmGridPoint, radius) - offsetof(AbmGridPoint, nameWidth), 12);
#endif

    if (sizeof(void *) == 4) {
        CHECK_EQ(sizeof(AbmGridPoint), 80);
#if defined(FFX_ABM_123_ICONS)
        CHECK_EQ(sizeof(AbmNode), 36);
        CHECK_EQ(ABM_WORK_ADDR, 0x1E6E1F0);
        CHECK_EQ(ABM_MENU_ADDR, 0x1E6BAE8);
        CHECK_EQ(ABM_SAMPLE_ADDR, 0x1E53AE8);
#elif defined(FFX_ABM_FOUR_LINKS)
        CHECK_EQ(sizeof(AbmNode), 36);
        CHECK_EQ(ABM_WORK_ADDR, 0x1E6E0A0);
        CHECK_EQ(ABM_MENU_ADDR, 0x1E6B998);
        CHECK_EQ(ABM_SAMPLE_ADDR, 0x1E53998);
#else
        CHECK_EQ(sizeof(AbmNode), 40);
        CHECK_EQ(ABM_WORK_ADDR, 0x1E6D0A0);
        CHECK_EQ(ABM_MENU_ADDR, 0x1E6A998);
        CHECK_EQ(ABM_SAMPLE_ADDR, 0x1E52998);
#endif
    }
}

int main(void)
{
    testBattleLayouts();
    testControllerAndAtelLayouts();
    testMessageAndGlyphLayouts();
    testSphereGridLayouts();
    if (s_Failed) {
        fprintf(stderr, "region_layouts (%s): %d check(s) failed\n", activeTargetName(), s_Failed);
        return 1;
    }
    printf("region_layouts (%s): all checks passed\n", activeTargetName());
    return 0;
}
