/* What the Escape menu holds and how it reacts. */
#include "menu.h"
#include "update_install.h"
#include "ffx_debug_menus.h"
#include <SDL3/SDL.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct Choice {
    const char *label, *help;
    size_t offset;
    int count;
    const char *const *names;   /* two: both are shown side by side */
    int clamp;                  /* stops at the ends */
} Choice;

static const char *const s_OffOn[] = { "OFF", "ON" };
static const char *const s_OnOff[] = { "ON", "OFF" };
static const char *const s_Aspect[] = { "4:3", "16:10", "16:9", "21:9", "Auto (Window)" };
static const char *const s_Resolution[] = { "1x", "2x", "3x", "4x", "5x" };
static const char *const s_Vsync[] = { "Auto", "On", "Off" };
static const char *const s_Scaling[] = { "Smooth", "Sharp", "Pixels" };
static const char *const s_Sharpen[] = { "Off", "Subtle", "Medium", "Strong" };
static const char *const s_Bloom[] = { "Off", "Subtle", "Medium", "Strong" };
static const char *const s_ColorGrade[] = { "PS2 Authentic", "De-band", "Subtle", "Vivid" };
static const char *const s_Crt[] = { "Off", "Scanlines", "Trinitron" };
static const char *const s_Aniso[] = { "Off", "4x", "8x" };
static const char *const s_Aa[] = { "Off", "FXAA", "FXAA High" };
static const char *const s_FpsCap[] = { "Original (50/60 Hz)", "60 FPS", "120 FPS", "144 FPS", "Monitor Refresh" };
static const char *const s_Renderer[] = { "GS Accurate", "Software", "Native GPU" };
static const char *const s_Speed[] = { "1x", "1.5x", "2x", "3x", "4x", "8x" };
static const char *const s_TurboAudio[] = { "Fast", "Normal" };
static const char *const s_Encounters[] = { "Normal", "None", "More (3x)" };
static const char *const s_BugfixPreset[] = { "Vanilla", "Recommended" };
static const char *const s_ButtonPrompts[] = { "Auto", "PlayStation", "Xbox", "Nintendo", "Keyboard" };
static const char *const s_FixedDamage[] = { "Off", "9,999", "99,999" };
static const char *const s_Vibration[] = { "Off", "25%", "50%", "75%", "100%" };
static const char *const s_Volume[] = { "0%", "5%", "10%", "15%", "20%", "25%", "30%", "35%", "40%", "45%", "50%",
                                        "55%", "60%", "65%", "70%", "75%", "80%", "85%", "90%", "95%", "100%" };

#define CHOICE(label, member, names, clamp, help) { label, help, offsetof(Settings, member), sizeof(names) / sizeof(*names), names, clamp }
static const Choice s_Graphics[] = {
    CHOICE("Fullscreen", fullscreen, s_OffOn, 0, "Use the whole screen. F11 does the same."),
    CHOICE("Aspect ratio", aspect, s_Aspect, 1, "Wide scenes show more at the sides. Movies and menus stay 4:3."),
    CHOICE("Pin HUD to edges", wideHudEdge, s_OffOn, 0, "Move the field minimap and battle HUD (command menu, status, CTB bar) to the widescreen edges."),
    CHOICE("Resolution", resolution, s_Resolution, 1, "How finely the GPU draws. 1x is the original, 512 by 416."),
    CHOICE("Picture scaling", scaling, s_Scaling, 0, "How the game's picture is enlarged to the window."),
    CHOICE("Sharpening (CAS)", sharpen, s_Sharpen, 1, "AMD FidelityFX Contrast Adaptive Sharpening without ringing."),
    CHOICE("Bloom glow", bloom, s_Bloom, 1, "Soft glow for pyreflies, magic, water and Zanarkand lights."),
    CHOICE("Color polish", colorGrade, s_ColorGrade, 0, "32-bit de-banding and optional vibrance. Authentic keeps PS2 output."),
    CHOICE("CRT filter", crt, s_Crt, 0, "Optional CRT scanlines or Sony Trinitron aperture grille."),
    CHOICE("Anisotropic filter", aniso, s_Aniso, 1, "Sharper textures on angled floors and roads (GPU renderer)."),
    CHOICE("Anti-aliasing", aa, s_Aa, 1, "FXAA edge smoothing to reduce jagged edges on 3D geometry."),
    CHOICE("Smooth pacing", smoothPacing, s_OffOn, 0, "High-precision frame pacing for 60/120Hz displays."),
    CHOICE("Camera smoothing", cameraSmooth, s_OffOn, 0, "Subtle camera matrix smoothing with automatic cut detection."),
    CHOICE("Frame rate", fpsCap, s_FpsCap, 1, "Presentation refresh rate. Game logic stays deterministic at 50/60 Hz."),
    CHOICE("Interpolation", interpolate, s_OffOn, 0, "Interpolate camera and character transforms between logic ticks."),
    CHOICE("VSync", vsync, s_Vsync, 0, "On waits for the screen. Off may tear. The game's speed stays."),
    CHOICE("Renderer", software, s_Renderer, 0, "Native GPU: fast hardware Metal/Vulkan/D3D12. GS Accurate: PS2 compute. Software: CPU."),
    CHOICE("Frame counter", showFps, s_OffOn, 0, "Show how many pictures the game draws in a second."),
};
static const Choice s_Audio[] = {
    CHOICE("Master volume", volume, s_Volume, 1, "Overall volume of music, voices, sound effects and FMVs."),
    CHOICE("Music volume", musicVolume, s_Volume, 1, "Volume of background music (BGM)."),
    CHOICE("Voice volume", voiceVolume, s_Volume, 1, "Volume of cutscene and battle voices."),
    CHOICE("SFX volume", sfxVolume, s_Volume, 1, "Volume of menus, footsteps, and battle sound effects."),
    CHOICE("FMV volume", fmvVolume, s_Volume, 1, "Volume of full-motion video (FMV) audio."),
    CHOICE("Sound", mute, s_OnOff, 0, "Silence everything without changing the volume."),
    CHOICE("In background", muteInBackground, s_OnOff, 0, "Sound while another window is in front."),
    CHOICE("Turbo audio", turboNormalAudio, s_TurboAudio, 0, "Normal keeps music at 1x speed during Tab turbo; Fast speeds up audio with the game."),
};
static const Choice s_Game[] = {
    CHOICE("Game speed", speed, s_Speed, 1, "F3 cycles speed. Hold Tab: as fast as possible."),
    CHOICE("PAL 60 Hz", pal60, s_OffOn, 0, "Run the PAL disc at full 60 Hz NTSC speed with pitch-correct audio."),
    CHOICE("Background pause", pauseInBackground, s_OffOn, 0, "Stop the game while another window is in front."),
    CHOICE("Check for updates", checkUpdates, s_OffOn, 0, "Check GitHub at most once a day for a newer release."),
};
static const Choice s_Qol[] = {
    CHOICE("Cutscene skip", cutsceneSkip, s_OffOn, 0, "Press Start/Enter in a cutscene to pause & skip, or F5 / Start+Select."),
    CHOICE("Random encounters", encounters, s_Encounters, 0, "Normal, disable random encounters, or triple encounter rate (3x)."),
    CHOICE("Shared AP", sharedAp, s_OffOn, 0, "All joined party members earn battle AP without taking a turn."),
    CHOICE("Always Sensor", alwaysSensor, s_OffOn, 0, "Always display enemy HP, MP, and weaknesses in battle."),
    CHOICE("Autosave", autosave, s_OffOn, 0, "Write a backup save (autosave.bin) on major map and event transitions."),
    CHOICE("Fast Sphere Grid", fastSphereGrid, s_OffOn, 0, "Speed up Sphere Grid cursor and node homing by 3x."),
    CHOICE("Lightning HUD", lightningHud, s_OffOn, 0, "Show the Thunder Plains lightning dodge counter on screen."),
    CHOICE("10x Arena capture", capture10x, s_OffOn, 0, "Capturing 1 fiend counts as 10 for the Monster Arena (max 10)."),
    CHOICE("100% item drops", boostDrops, s_OffOn, 0, "Guarantee post-battle item drops whenever an enemy has a drop item."),
    CHOICE("Lulu Fury fix", luluOverdriveFix, s_OffOn, 0, "Lift Lulu's Fury Overdrive damage penalty and allow Magic Booster."),
    CHOICE("Detailed models", forceHighPoly, s_OffOn, 0, "Use detailed cutscene models (c101-c108, wedding) everywhere with live fingers, mouths and expressions."),
    CHOICE("Wedding Dress Yuna", weddingYuna, s_OffOn, 0, "Mod: Yuna wears her Bevelle wedding dress (c121) with remapped animations & skirt flow."),
    CHOICE("Play as Yuna on field", fieldYuna, s_OffOn, 0, "Mod: Play as Yuna on field maps (combines with Wedding Dress Yuna)."),
    CHOICE("Auto-battle", autoBattle, s_OffOn, 0, "Automatically attack on party turns in battle. F7 toggles anytime."),
};
static const Choice s_Bugfixes[] = {
    CHOICE("Original bugfixes", bugfixes, s_BugfixPreset, 0, "Master preset: Vanilla PS2 behavior or all recommended bugfixes."),
    CHOICE("Blast Punch hang", fixBlastPunch, s_OffOn, 0, "Overlay 09230: detach particle node before re-init to prevent hang."),
    CHOICE("Delta Attack pointer", fixDeltaAttack, s_OffOn, 0, "Overlays 09559/09655/09711/09712: pass actor instead of Chr pointer."),
    CHOICE("Particle RNG (opu_vran)", fixOpuVran, s_OffOn, 0, "Do not reset VU0 RNG seed back to z after generating w."),
    CHOICE("FMV macroblock pack", fixMoviePack, s_OffOn, 0, "SaMovPackDecodedToU8: pack 12 groups (1 macroblock) instead of 24."),
    CHOICE("Underwater battle SFX", fixUnderwaterSfx, s_OffOn, 0, "Keep se008028.sep in SndSepClearMask during map 32 battle."),
    CHOICE("Misc original bugs", fixMiscBugs, s_OffOn, 0, "TOBtlDrawStatusWin, Sg_EventjumpInit, yiPalette_Update, MsScaleAboutPoint."),
    CHOICE("Widescreen chr clip", fixWidescreenChr, s_OffOn, 0, "Widen character clip frustum and screen bounds in 16:9 / 21:9."),
    CHOICE("EE FPU NaN/Inf guard", fixFpuClamp, s_OffOn, 0, "Prevent IEEE NaN/Inf in cloth physics, polar angles, and geometry."),
    CHOICE("Auron ponytail", fixAuronPonytail, s_OffOn, 0, "Shift young Auron's ponytail UVs (c045) onto the black hair strip."),
    CHOICE("Auron sword", fixHiddenWeapon, s_OffOn, 0, "Hide Auron's attached sword when he is hidden in the ending (event 325)."),
    CHOICE("Seymour face", fixSeymourWedding, s_OffOn, 0, "Fix Seymour's collapsed jaw and stiff fingers in Bevelle wedding (c122)."),
    CHOICE("Kimahri pointing", fixKimahriPoint, s_OffOn, 0, "Make Kimahri point along the path toward Yuna in Macalania Woods (event 206)."),
    CHOICE("Kimahri hair", fixKimahriHair, s_OffOn, 0, "Hide the two stray side triangles in Kimahri's low-poly hair (c004)."),
};
static const Choice s_Controls[] = {
    CHOICE("Button prompts", buttonPrompts, s_ButtonPrompts, 0, "Controller button names in menus. Auto detects the active gamepad."),
    CHOICE("Vibration strength", vibration, s_Vibration, 1, "The game's own Config must have Vibration on as well."),
};
static const Choice s_Debug[] = {
    CHOICE("Engine debug mode", dbgEngineDebug, s_OffOn, 0, "Original ffx_debugmode: free camera, collision wireframes, debug hooks."),
    CHOICE("Effect/spell debug", dbgEffectDebug, s_OffOn, 0, "Original g_OpDebugMode: enable particle and battle effect debugger."),
    CHOICE("Menu/shop debug HUD", dbgMenuDebugHud, s_OffOn, 0, "Original g_TODebugPrintFlag: show shop, menu task, and pad debug overlays."),
    CHOICE("Blitzball cheats", dbgBlitzCheats, s_OffOn, 0, "Keep Besaid Aurochs at Lv 99, 99-game contracts, and all 60 techs unlocked."),
    CHOICE("Party invincible", dbgInvincible, s_OffOn, 0, "Original g_BtlDebugNoDamageParty: party takes 0 damage in battle."),
    CHOICE("Free MP & Overdrive", dbgFreeMp, s_OffOn, 0, "Original g_BtlDebugFreeMp + g_BtlDebugNoCost: 0 MP and always-ready Overdrives."),
    CHOICE("Always hit & crit", dbgAlwaysCrit, s_OffOn, 0, "Original g_BtlDebugAlwaysHit + g_BtlDebugAlwaysCrit: 100% hit, steal, and crits."),
    CHOICE("Fixed damage", dbgFixedDamage, s_FixedDamage, 0, "Original g_BtlDebugDamage10000 / 100000: force 9,999 or 99,999 damage."),
    CHOICE("100x AP & Gil", dbgApGil100x, s_OffOn, 0, "Original g_BtlDebugApX100 + g_BtlDebugGilX100: 100x battle AP and Gil."),
    CHOICE("Always rare steal", dbgRareSteal, s_OffOn, 0, "Original g_BtlDebugRareSteal: always receive the rare steal item."),
    CHOICE("Always first strike", dbgFirstStrike, s_OffOn, 0, "Original g_BtlFirstAttackSet: always get a preemptive strike in battle."),
};

typedef struct DebugActionRow {
    const char *label, *value, *help;
    int action;
    unsigned int discBit;       /* 0: always available; otherwise FFX_DBG_DISC_EVENT_* */
    int closesMenu;             /* 1: close Escape menu to enter the in-game menu/event immediately */
} DebugActionRow;

static const DebugActionRow s_DebugActions[] = {
    { "Developer Debug Menu", "Open (Event 1)",  "Original Square debug menu (katano/ishii/menu/sound/nakazawa).", FFX_DBG_EVENT_DEV_MENU,       FFX_DBG_DISC_EVENT_1,   1 },
    { "Debug Boot Room",      "Open (Event 0)",  "Original ffx_debugmode startup room (Event 0, map 1).",          FFX_DBG_EVENT_BOOT_ROOM,      FFX_DBG_DISC_EVENT_0,   1 },
    { "Blitzball Stadium",    "Open (Event 347)","Jump straight to the Blitzball Stadium menu (League/Cup/Teams).", FFX_DBG_EVENT_BLITZ_STADIUM,  FFX_DBG_DISC_EVENT_347, 1 },
    { "Blitzball Tutorial",   "Open (Event 355)","Jump straight to the Blitzball Tutorial menu.",                   FFX_DBG_EVENT_BLITZ_TUTORIAL, FFX_DBG_DISC_EVENT_355, 1 },
    { "Blitz: Max Aurochs",   "Apply",           "Set Besaid Aurochs to Lv 99, 9999 EXP, 99 contracts & 60 techs.", FFX_DBG_BLITZ_MAX_TEAM,       0,                      0 },
    { "Blitz: All 60 Techs",  "Apply",           "Unlock all 60 Blitzball techniques for all 60 players.",          FFX_DBG_BLITZ_ALL_TECHS,      0,                      0 },
    { "Save Anywhere",        "Open",            "Open the in-game Save Sphere menu from any field.",               FFX_DBG_MENU_SAVE,            0,                      1 },
    { "Load Game",            "Open",            "Open the in-game Load Game menu from any field.",                 FFX_DBG_MENU_LOAD,            0,                      1 },
    { "Item Shop",            "Open",            "Open the built-in Item Shop menu (TK_MENU_MODE_ITEM_SHOP).",      FFX_DBG_MENU_ITEM_SHOP,       0,                      1 },
    { "Weapon Shop",          "Open",            "Open the built-in Weapon Shop menu (TK_MENU_MODE_WEAPON_SHOP).",  FFX_DBG_MENU_WEAPON_SHOP,     0,                      1 },
    { "Name Entry",           "Open",            "Open the built-in Name Entry screen (TK_MENU_MODE_NAME_ENTRY).",  FFX_DBG_MENU_NAME_ENTRY,      0,                      1 },
    { "Airship Bridge",       "Open (Event 322)","Jump directly to the Fahrenheit Airship Bridge (Event 322).",     FFX_DBG_EVENT_AIRSHIP_BRIDGE, 0,                      1 },
    { "New Game / Grid",      "Open (Event 23)", "Jump to New Game Sphere Grid selection (Event 23).",              FFX_DBG_EVENT_NEW_GAME,       0,                      1 },
    { "Sample Debug",         "Open (Event 2)",  "Version-specific Event 1 sub-menu: Sample test scene.",        FFX_DBG_EVENT_SAMPLE,         FFX_DBG_DISC_EVENT_2,   1 },
    { "Sample 2 Debug",       "Open (Event 3)",  "Version-specific Event 1 sub-menu: Sample 2 test scene.",      FFX_DBG_EVENT_SAMPLE2,        FFX_DBG_DISC_EVENT_3,   1 },
    { "Sasaoka Event Debug",  "Open (Event 4)",  "Version-specific Event 1 sub-menu: Sasaoka event test.",       FFX_DBG_EVENT_SASAOKA_EV,     FFX_DBG_DISC_EVENT_4,   1 },
    { "Katano Debug",         "Open (Event 5)",  "Version-specific Event 1 sub-menu: Katano event test.",        FFX_DBG_EVENT_KATANO,         FFX_DBG_DISC_EVENT_5,   1 },
    { "Camera Debug",         "Open (Event 6)",  "Version-specific Event 1 sub-menu: Camera test.",              FFX_DBG_EVENT_CAMERA,         FFX_DBG_DISC_EVENT_6,   1 },
    { "Sugimoto Debug",       "Open (Event 7)",  "Version-specific Event 1 sub-menu: Sugimoto test.",            FFX_DBG_EVENT_SUGIMOTO,       FFX_DBG_DISC_EVENT_7,   1 },
    { "Version Debug 8",      "Open (Event 8)",  "Version-specific Event 1 sub-menu (Event 8).",                 FFX_DBG_EVENT_DEBUG8,         FFX_DBG_DISC_EVENT_8,   1 },
    { "Sound Debug",          "Open (Event 9)",  "Version-specific Event 1 sub-menu: Sound test.",               FFX_DBG_EVENT_SOUND,          FFX_DBG_DISC_EVENT_9,   1 },
    { "Yanagimachi Debug",    "Open (Event 10)", "Version-specific Event 1 sub-menu: Yanagimachi field test.",   FFX_DBG_EVENT_YANAGIMACHI,    FFX_DBG_DISC_EVENT_10,  1 },
    { "Sasaoka Map Debug",    "Open (Event 11)", "Version-specific Event 1 sub-menu: Sasaoka movie/map test.",   FFX_DBG_EVENT_SASAOKA,        FFX_DBG_DISC_EVENT_11,  1 },
    { "Version Debug 12",     "Open (Event 12)", "Version-specific Event 1 sub-menu (Event 12).",                FFX_DBG_EVENT_DEBUG12,        FFX_DBG_DISC_EVENT_12,  1 },
    { "Minekawa Sound",       "Open (Event 13)", "Version-specific Event 1 sub-menu: Minekawa sound test.",         FFX_DBG_EVENT_MINEKAWA,       FFX_DBG_DISC_EVENT_13,  1 },
    { "Menu Debug",           "Open (Event 14)", "Version-specific Event 1 sub-menu: Menu test.",                   FFX_DBG_EVENT_MENU_TEST,      FFX_DBG_DISC_EVENT_14,  1 },
    { "Ishii Field Debug",    "Open (Event 15)", "Version-specific Event 1 sub-menu: Ishii field test.",            FFX_DBG_EVENT_ISHII,          FFX_DBG_DISC_EVENT_15,  1 },
    { "Nakazawa Test Map",    "Open (Event 25)", "Version-specific Event 1 sub-menu: Nakazawa test map.",           FFX_DBG_EVENT_NAKAZAWA,       FFX_DBG_DISC_EVENT_25,  1 },
    { "Monster/Sphere Test",  "Open (Event 378)","Version-specific Event 1 sub-menu: Monster & Sphere Grid test.",  FFX_DBG_EVENT_MONSTER_SPHERE, FFX_DBG_DISC_EVENT_378, 1 },
    { "Full Party & Aeons",   "Apply",           "Original MsDebugFullMember + MsDebugFullSummon (all 18 slots).",  FFX_DBG_CMD_FULL_PARTY,       0,                      0 },
    { "Max Stats (99999)",    "Apply",           "Original MsDebugFullStats: 99,999 HP, 9,999 MP, 255 all stats.",  FFX_DBG_CMD_FULL_STATS,       0,                      0 },
    { "All Commands",         "Apply",           "Original MsDebugFullCommand: unlock all skills, magic & limits.", FFX_DBG_CMD_FULL_COMMANDS,    0,                      0 },
    { "All Items x99",        "Apply",           "Original MsDebugFullItem: 99 of all 112 inventory items.",        FFX_DBG_CMD_FULL_ITEMS,       0,                      0 },
    { "Max Gil & 98 S.Lv",    "Apply",           "Original MsDebugFullGill + MsDebugSetAllSP (999M Gil, 98 S.Lv).", FFX_DBG_CMD_MAX_GIL_SP,       0,                      0 },
    { "All Al Bhed Primers",  "Apply",           "Unlock all 26 Al Bhed Primers (Native_c028_ImportantSetAll).",    FFX_DBG_CMD_ALL_ALBHED,       0,                      0 },
    { "Overdrive Modes: 1",   "Apply",           "Original MsDebugAbilityOne: 1 use left for all Overdrive modes.", FFX_DBG_CMD_OVERDRIVE_MODES,  0,                      0 },
    { "Battle: Foes 1 HP",    "Apply",           "Original MsDebugWeakMonsters(1): set active battle foes to 1 HP.",FFX_DBG_CMD_WEAK_MONSTERS,    0,                      0 },
    { "Battle: Heal Party",   "Apply",           "Original MsDebugWeakParty(0): fully heal party HP in battle.",    FFX_DBG_CMD_HEAL_PARTY,       0,                      0 },
};
enum { DEBUG_ACTIONS = sizeof(s_DebugActions) / sizeof(*s_DebugActions) };

/* the order of the rows after s_Controls: indices of Settings.keys */
static const unsigned char s_Order[PAD_KEYS] = { 12, 14, 15, 13, 6, 5, 7, 4, 2, 3, 0, 1, 11, 8, 9, 10, 22, 23, 20, 21, 18, 19, 16, 17 };
enum { CONTROLS = sizeof(s_Controls) / sizeof(*s_Controls), DISC_IMAGE = 0, DISC_CARD, DISC_EDITOR, DISC_ROWS };

static const Choice *choices(int page, int *count)
{
    switch (page) {
    case MENU_GRAPHICS:
        *count = sizeof(s_Graphics) / sizeof(*s_Graphics);
        return s_Graphics;
    case MENU_CONTROLS:
        *count = CONTROLS;
        return s_Controls;
    case MENU_AUDIO:
        *count = sizeof(s_Audio) / sizeof(*s_Audio);
        return s_Audio;
    case MENU_GAME:
        *count = sizeof(s_Game) / sizeof(*s_Game);
        return s_Game;
    case MENU_QOL:
        *count = sizeof(s_Qol) / sizeof(*s_Qol);
        return s_Qol;
    case MENU_BUGFIXES:
        *count = sizeof(s_Bugfixes) / sizeof(*s_Bugfixes);
        return s_Bugfixes;
    case MENU_DEBUG:
        *count = sizeof(s_Debug) / sizeof(*s_Debug);
        return s_Debug;
    }
    *count = 0;
    return 0;
}

int menuRows(int page)
{
    int count;

    choices(page, &count);
    if (page == MENU_CONTROLS) {
        return count + PAD_KEYS + 1;
    }
    if (page == MENU_DEBUG) {
        return count + DEBUG_ACTIONS;
    }
    return page == MENU_DISC ? DISC_ROWS : count;
}

int menuRowCount(const Menu *m)
{
    int n = menuRows(m->page);

    if (m->page == MENU_GRAPHICS && m->updateTag[0] != 0) {
        n++;
    }
    return n;
}

const char *menuPageName(int page)
{
    static const char *const names[MENU_PAGES] = { "Graphics", "Controls", "Audio", "Game", "QoL", "Bugfixes", "Debug", "Disc & Saves" };

    return names[page];
}

const char *menuActionName(int action)
{
    static const char *const names[MENU_ACTIONS] = { "Restore defaults", "Resume game", "Quit game" };

    return names[action];
}

static const char *baseName(const char *path)
{
    const char *name = path;

    for (; *path; path++) {
        if ((*path == '/' || *path == '\\') && path[1]) {
            name = path + 1;
        }
    }
    return name;
}

int menuPromptStyle(const Menu *m)
{
    if (m->s.buttonPrompts != PROMPTS_AUTO) {
        return m->s.buttonPrompts;
    }
    return m->detectedPrompts >= PROMPTS_PLAYSTATION && m->detectedPrompts < PROMPTS_COUNT ? m->detectedPrompts : PROMPTS_KEYBOARD;
}

const char *menuFooter(const Menu *m)
{
    switch (menuPromptStyle(m)) {
    case PROMPTS_PLAYSTATION:
        return "D-Pad select and change     L1 / R1 page     Cross confirm     Circle resume";
    case PROMPTS_XBOX:
        return "D-Pad select and change     LB / RB page     A confirm     B resume";
    case PROMPTS_NINTENDO:
        return "D-Pad select and change     L / R page     B confirm     A resume";
    default:
        return "Arrows select and change     Tab page     Enter confirm     Esc resume";
    }
}

static const char *padName(int button, int style)
{
    static const char *const psNames[] = {
        "Cross", "Circle", "Square", "Triangle", "Share", "PS", "Options", "L3", "R3", "L1", "R1",
        "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    };
    static const char *const xboxNames[] = {
        "A", "B", "X", "Y", "View", "Xbox", "Menu", "LS", "RS", "LB", "RB",
        "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    };
    static const char *const nintendoNames[] = {
        "B", "A", "Y", "X", "-", "Home", "+", "LS", "RS", "L", "R",
        "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    };
    static const char *const genericNames[] = {
        "South", "East", "West", "North", "Back", "Guide", "Start", "Left stick", "Right stick", "Left shoulder", "Right shoulder",
        "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    };
    const char *const *names = style == PROMPTS_PLAYSTATION ? psNames :
                               style == PROMPTS_XBOX ? xboxNames :
                               style == PROMPTS_NINTENDO ? nintendoNames : genericNames;
    const char *name;

    if (button == PAD_UNBOUND) {
        return "None";
    }
    if (button == PAD_LEFT_TRIGGER) {
        return style == PROMPTS_PLAYSTATION ? "L2" : style == PROMPTS_XBOX ? "LT" : style == PROMPTS_NINTENDO ? "ZL" : "Left trigger";
    }
    if (button == PAD_RIGHT_TRIGGER) {
        return style == PROMPTS_PLAYSTATION ? "R2" : style == PROMPTS_XBOX ? "RT" : style == PROMPTS_NINTENDO ? "ZR" : "Right trigger";
    }
    if (button >= 0 && button < (int)(sizeof(genericNames) / sizeof(*genericNames))) {
        return names[button];
    }
    name = SDL_GetGamepadStringForButton((SDL_GamepadButton)button);
    return name ? name : "?";
}

static const char *keyName(int scancode)
{
    const char *name;

    if (scancode == SDL_SCANCODE_UNKNOWN) {
        return "None";
    }
    /* the name in the keyboard's layout, else the American one */
    name = SDL_GetKeyName(SDL_GetKeyFromScancode((SDL_Scancode)scancode, SDL_KMOD_NONE, false));

    if (!name || !*name) {
        name = SDL_GetScancodeName((SDL_Scancode)scancode);
    }
    return name && *name ? name : "?";
}

void menuRow(const Menu *m, int row, MenuRow *r)
{
    static char value[128];
    int count, index;
    const Choice *c = choices(m->page, &count);

    memset(r, 0, sizeof(*r));
    if (m->page == MENU_GRAPHICS && m->updateTag[0] != 0 && row == count) {
        r->label = "Update";
        r->value = value;
        r->kind = MENU_ROW_OPEN;
        switch (m->updateState) {
        case UPDATE_IDLE:
            snprintf(value, sizeof(value), "%s %s", m->updateCan ? "Install" : "Open the page of", m->updateTag);
            r->help = m->updateCan ? "Confirm downloads and installs it. Saves and settings stay." : "Confirm opens the GitHub release page in your browser.";
            break;
        case UPDATE_DOWNLOADING:
            snprintf(value, sizeof(value), "Downloading %d%%", m->updatePercent);
            r->help = "You can go on playing meanwhile.";
            break;
        case UPDATE_INSTALLING:
            r->value = "Installing";
            r->help = "This takes a few seconds.";
            break;
        case UPDATE_INSTALLED:
            r->value = "Restart to finish";
            r->help = "Save, quit and start the game again to play the new version.";
            break;
        default:
            r->value = "Failed. Open the page";
            r->help = m->updateWhy;
        }
        return;
    }
    if (row < count) {
        c += row;
        r->label = c->label;
        r->help = c->help;
        r->chosen = *(const int *)((const char *)&m->s + c->offset);
        r->value = c->names[r->chosen];
        r->kind = c->count == 2 ? MENU_ROW_SWITCH : MENU_ROW_STEP;
        if (c->count == 2) {      /* like the game: ON stands on the left */
            int swap = c->names == s_OffOn;

            r->choices[0] = c->names[swap];
            r->choices[1] = c->names[!swap];
            r->chosen ^= swap;
        }
    } else if (m->page == MENU_CONTROLS) {
        if (row - count == PAD_KEYS) {
            r->label = "Soft reset";
            r->kind = MENU_ROW_BIND;
            r->help = "Hold ~0.5s in-game to soft reset (L1+R1+L2+R2+Start+Select). Delete clears.";
            if (m->capturing && row == m->row) {
                r->value = "Press a key or button...";
                r->help = "Escape keeps the old one.";
            } else {
                snprintf(value, sizeof(value), "%s / %s", keyName(m->s.softResetKey),
                         padName(m->s.softResetPad, menuPromptStyle(m)));
                r->value = value;
            }
        } else {
            index = s_Order[row - count];
            r->label = settingsPadNames[index];
            r->kind = MENU_ROW_BIND;
            r->help = "Press Confirm, then the new key or button. Delete restores the default.";
            if (m->capturing && row == m->row) {
                r->value = index < PAD_BUTTONS ? "Press a key or button..." : "Press a key...";
                r->help = "Escape keeps the old one.";
            } else if (index < PAD_BUTTONS) {
                snprintf(value, sizeof(value), "%s / %s", keyName(m->s.keys[index]), padName(m->s.pads[index], menuPromptStyle(m)));
                r->value = value;
            } else {
                snprintf(value, sizeof(value), "%s", keyName(m->s.keys[index]));
                r->value = value;
            }
        }
    } else if (m->page == MENU_DEBUG) {
        const DebugActionRow *a = &s_DebugActions[row - count];

        r->label = a->label;
        r->kind = MENU_ROW_OPEN;
        r->help = a->help;
        if (a->discBit && m->debugDiscMask && !(m->debugDiscMask & a->discBit)) {
            r->value = "Not on disc";
        } else {
            r->value = a->value;
        }
    } else if (row == DISC_IMAGE) {
        r->label = "Disc image";
        r->kind = MENU_ROW_OPEN;
        r->value = *m->s.disc ? baseName(m->s.disc) : m->disc ? baseName(m->disc) : "Choose...";
        r->help = "Confirm chooses the image that the game starts with.";
    } else if (row == DISC_EDITOR) {
        r->label = "Save editor";
        r->kind = MENU_ROW_OPEN;
        r->value = !m->editor ? "Not installed" : m->card ? "Open..." : "None";
        r->help = m->editor ? "Change your saved games. Load a save again to see the changes." :
                              "Put ffx-save-editor in the folder of the game.";
    } else {
        r->label = "Memory card";
        r->kind = MENU_ROW_OPEN;
        r->value = m->card ? "Open folder..." : "None";
        r->help = m->card ? "Your saved games are in this folder." : "This run was started without a card.";
    }
}

const char *menuHelp(const Menu *m)
{
    static const char *const actions[MENU_ACTIONS] = {
        "Restore the settings of this page only.", "Close this menu and go on.", "Progress since the last save is lost.",
    };
    MenuRow r;

    if (*m->status) {
        return m->status;
    }
    if (m->row >= menuRowCount(m)) {
        return actions[m->action];
    }
    menuRow(m, m->row, &r);
    return r.help;
}

void menuStatus(Menu *m, const char *text)
{
    snprintf(m->status, sizeof(m->status), "%s", text);
    m->dirty = 1;
}

void menuOpen(Menu *m)
{
    m->open = m->dirty = 1;
    m->capturing = m->sureToQuit = m->want = 0;
    m->row = m->scroll = 0;
    m->action = MENU_RESUME;
    *m->status = 0;
}

static void changed(Menu *m)
{
    m->changed = m->dirty = 1;
}

void menuScroll(Menu *m, int rows)
{
    int most = menuRowCount(m) - MENU_VISIBLE;
    int scroll = m->scroll + rows;

    scroll = scroll > most ? most : scroll;
    scroll = scroll < 0 ? 0 : scroll;
    m->dirty |= scroll != m->scroll;
    m->scroll = scroll;
}

void menuSelect(Menu *m, int row, int action)
{
    int rows = menuRowCount(m);

    if (m->capturing || (row == m->row && (row < rows || action == m->action))) {
        return;
    }
    m->row = row;
    if (row >= rows) {
        m->action = action;
    } else if (row < m->scroll) {
        menuScroll(m, row - m->scroll);
    } else if (row >= m->scroll + MENU_VISIBLE) {
        menuScroll(m, row - m->scroll - MENU_VISIBLE + 1);
    }
    m->sureToQuit = 0;
    *m->status = 0;
    m->dirty = 1;
}

void menuPage(Menu *m, int page)
{
    m->page = (page + MENU_PAGES) % MENU_PAGES;
    m->row = m->scroll = m->capturing = m->sureToQuit = 0;
    m->action = MENU_RESUME;
    *m->status = 0;
    m->dirty = 1;
}

static void step(Menu *m, int by, int around)
{
    int count, *value, next;
    const Choice *c = choices(m->page, &count);

    if (m->row >= count) {
        return;
    }
    c += m->row;
    value = (int *)((char *)&m->s + c->offset);
    next = *value + by;
    if (c->clamp && !around) {
        next = next < 0 ? 0 : next >= c->count ? c->count - 1 : next;
    }
    next = (next + c->count) % c->count;
    if (next != *value) {
        *value = next;
        if (m->page == MENU_BUGFIXES) {
            if (m->row == 0) {
                m->s.fixBlastPunch = m->s.fixDeltaAttack = m->s.fixOpuVran = m->s.fixMoviePack =
                    m->s.fixUnderwaterSfx = m->s.fixMiscBugs = m->s.fixWidescreenChr = m->s.fixFpuClamp =
                    m->s.fixAuronPonytail = m->s.fixHiddenWeapon = m->s.fixSeymourWedding =
                    m->s.fixKimahriPoint = m->s.fixKimahriHair = next;
            } else {
                int all = m->s.fixBlastPunch && m->s.fixDeltaAttack && m->s.fixOpuVran &&
                          m->s.fixMoviePack && m->s.fixUnderwaterSfx && m->s.fixMiscBugs &&
                          m->s.fixWidescreenChr && m->s.fixFpuClamp && m->s.fixAuronPonytail &&
                          m->s.fixHiddenWeapon && m->s.fixSeymourWedding && m->s.fixKimahriPoint &&
                          m->s.fixKimahriHair;
                m->s.bugfixes = all ? 1 : 0;
            }
        }
        *m->status = 0;
        changed(m);
    }
}

static void restore(Menu *m)
{
    int count, i;
    const Choice *c = choices(m->page, &count);

    for (i = 0; i < count; i++) {
        *(int *)((char *)&m->s + c[i].offset) = *(const int *)((const char *)&settingsDefaults + c[i].offset);
    }
    if (m->page == MENU_CONTROLS) {
        memcpy(m->s.keys, settingsDefaults.keys, sizeof(m->s.keys));
        memcpy(m->s.pads, settingsDefaults.pads, sizeof(m->s.pads));
        m->s.softResetKey = settingsDefaults.softResetKey;
        m->s.softResetPad = settingsDefaults.softResetPad;
    }
    if (m->page == MENU_DISC) {
        *m->s.disc = 0;
    }
    changed(m);
    menuStatus(m, "The settings of this page are the original ones again.");
}

/* Two buttons never share a key: the one that had it gets the old one. */
static int bind(Menu *m, int *all, int count, int index, int value)
{
    int i;

    *m->status = 0;
    for (i = 0; i < count; i++) {
        if (i != index && all[i] == value) {
            all[i] = all[index];
            snprintf(m->status, sizeof(m->status), "Swapped with %s.", settingsPadNames[i]);
        }
    }
    all[index] = value;
    m->capturing = 0;
    changed(m);
    return 1;
}

static int isSoftResetRow(const Menu *m)
{
    return m->page == MENU_CONTROLS && m->row == CONTROLS + PAD_KEYS;
}

static int bindIndex(const Menu *m)
{
    return m->page == MENU_CONTROLS && m->row >= CONTROLS && m->row < CONTROLS + PAD_KEYS ? s_Order[m->row - CONTROLS] : -1;
}

int menuBindKey(Menu *m, int scancode)
{
    /* Escape, the function keys and Tab belong to the program */
    if (!m->capturing || scancode == SDL_SCANCODE_ESCAPE || scancode == SDL_SCANCODE_F2 || scancode == SDL_SCANCODE_F3 ||
        scancode == SDL_SCANCODE_F4 || scancode == SDL_SCANCODE_F5 || scancode == SDL_SCANCODE_F6 ||
        scancode == SDL_SCANCODE_F7 || scancode == SDL_SCANCODE_F8 || scancode == SDL_SCANCODE_F9 ||
        scancode == SDL_SCANCODE_F10 || scancode == SDL_SCANCODE_F11 || scancode == SDL_SCANCODE_TAB || scancode <= 0) {
        return 0;
    }
    if (isSoftResetRow(m)) {
        *m->status = 0;
        m->s.softResetKey = scancode;
        m->capturing = 0;
        changed(m);
        return 1;
    }
    return bind(m, m->s.keys, PAD_KEYS, bindIndex(m), scancode);
}

int menuBindPad(Menu *m, int button)
{
    if (!m->capturing || button == SDL_GAMEPAD_BUTTON_GUIDE) {
        return 0;
    }
    if (isSoftResetRow(m)) {
        *m->status = 0;
        m->s.softResetPad = button;
        m->capturing = 0;
        changed(m);
        return 1;
    }
    if (bindIndex(m) >= PAD_BUTTONS) {
        return 0;
    }
    return bind(m, m->s.pads, PAD_BUTTONS, bindIndex(m), button);
}

static void act(Menu *m)
{
    switch (m->action) {
    case MENU_DEFAULTS:
        restore(m);
        break;
    case MENU_RESUME:
        m->open = 0;
        break;
    case MENU_QUIT:
        if (m->sureToQuit) {
            m->want = MENU_WANT_QUIT;
        } else {
            m->sureToQuit = 1;
            menuStatus(m, "Quit? Progress since the last save is lost. Confirm again to quit.");
        }
        break;
    }
}

static void confirm(Menu *m)
{
    int count;

    choices(m->page, &count);
    if (m->row >= menuRowCount(m)) {
        act(m);
    } else if (m->page == MENU_GRAPHICS && m->updateTag[0] != 0 && m->row == count) {
        if (m->updateState == UPDATE_IDLE || m->updateState == UPDATE_FAILED) {
            m->want = MENU_WANT_UPDATE;
        } else if (m->updateState == UPDATE_INSTALLED) {
            menuStatus(m, "Save, quit and start the game again to play the new version.");
        }
    } else if (m->row < count) {
        step(m, 1, 1);
    } else if (m->page == MENU_CONTROLS) {
        m->capturing = 1;
        *m->status = 0;
    } else if (m->page == MENU_DEBUG) {
        const DebugActionRow *a = &s_DebugActions[m->row - count];

        if (a->discBit && m->debugDiscMask && !(m->debugDiscMask & a->discBit)) {
            menuStatus(m, "This debug event was stripped from this disc version.");
        } else {
            m->want = MENU_WANT_DEBUG;
            m->wantDebug = a->action;
            if (a->closesMenu) {
                m->open = 0;
            } else {
                menuStatus(m, "Queued — applies as soon as you resume the game.");
            }
        }
    } else if (m->row == DISC_IMAGE) {
        m->want = MENU_WANT_DISC;
    } else if (m->row == DISC_EDITOR) {
        if (m->editor && m->card) {
            m->want = MENU_WANT_EDITOR;
        }
    } else if (m->card) {
        m->want = MENU_WANT_CARD;
    }
    m->dirty = 1;
}

void menuInput(Menu *m, MenuInput input)
{
    int rows = menuRowCount(m), index;

    if (m->capturing) {
        if (input == MENU_BACK) {
            m->capturing = 0;
            m->dirty = 1;
        }
        return;
    }
    switch (input) {
    case MENU_UP:
        menuSelect(m, m->row ? m->row - 1 : rows, m->action);
        break;
    case MENU_DOWN:
        menuSelect(m, m->row < rows ? m->row + 1 : 0, m->action);
        break;
    case MENU_LEFT:
    case MENU_RIGHT:
        if (m->row >= rows) {
            menuSelect(m, rows, (m->action + (input == MENU_LEFT ? MENU_ACTIONS - 1 : 1)) % MENU_ACTIONS);
        } else {
            step(m, input == MENU_LEFT ? -1 : 1, 0);
        }
        break;
    case MENU_PREVIOUS:
        menuPage(m, m->page - 1);
        break;
    case MENU_NEXT:
        menuPage(m, m->page + 1);
        break;
    case MENU_CONFIRM:
        confirm(m);
        break;
    case MENU_BACK:
        m->open = 0;
        break;
    case MENU_CLEAR:
        if (isSoftResetRow(m)) {
            *m->status = 0;
            m->s.softResetKey = settingsDefaults.softResetKey;
            m->s.softResetPad = settingsDefaults.softResetPad;
            changed(m);
        } else {
            index = bindIndex(m);
            if (index >= 0) {
                bind(m, m->s.keys, PAD_KEYS, index, settingsDefaults.keys[index]);
                if (index < PAD_BUTTONS) {
                    bind(m, m->s.pads, PAD_BUTTONS, index, settingsDefaults.pads[index]);
                }
            }
        }
        break;
    }
}
