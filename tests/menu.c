/* The Escape menu without a window: moving around, changing, binding, the settings file, and the places of the mouse.
 * test_menu FOLDER also writes a picture of each page. */
#include "menu.h"
#include "update_install.h"
#include "ffx_debug_menus.h"
#include "../port/graphics/gs.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

static int s_Failed;
#define CHECK(x) ((x) ? 0 : (s_Failed++, fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x)))

static void moving(void)
{
    Menu m = { .s = settingsDefaults };
    int i, page;

    menuOpen(&m);
    CHECK(m.open && m.page == MENU_GRAPHICS && m.row == 0);
    menuInput(&m, MENU_RIGHT);
    CHECK(m.s.fullscreen == 1 && m.changed);
    menuInput(&m, MENU_LEFT);
    CHECK(m.s.fullscreen == 0);
    for (page = 0; page < MENU_PAGES; page++) {
        int rows = menuRows(page);

        CHECK(m.page == page);
        for (i = 0; i <= rows; i++) {      /* through all rows and the buttons, back to the first */
            CHECK(m.row == i);
            CHECK(i == rows || (m.scroll <= i && i < m.scroll + MENU_VISIBLE));
            menuInput(&m, MENU_DOWN);
        }
        CHECK(m.row == 0 && m.scroll == 0);
        menuInput(&m, MENU_UP);
        CHECK(m.row == rows);
        menuInput(&m, MENU_NEXT);
    }
    CHECK(m.page == MENU_GRAPHICS);
    menuInput(&m, MENU_PREVIOUS);
    CHECK(m.page == MENU_DISC);
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_DISC);
    m.want = MENU_WANT_NOTHING;
    menuSelect(&m, 2, 0);                  /* the save editor needs a card, and to be there */
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_NOTHING);
    m.card = "card";
    m.editor = 1;
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_EDITOR);

    menuPage(&m, MENU_AUDIO);
    menuInput(&m, MENU_RIGHT);             /* the volume stops at the ends */
    CHECK(m.s.volume == VOLUME_STEPS);
    menuInput(&m, MENU_LEFT);
    CHECK(m.s.volume == VOLUME_STEPS - 1);
    m.s.speed = 2;
    menuInput(&m, MENU_UP);
    menuInput(&m, MENU_LEFT);
    CHECK(m.action == MENU_DEFAULTS);
    menuInput(&m, MENU_CONFIRM);           /* of this page only */
    CHECK(m.s.volume == VOLUME_STEPS && m.s.speed == 2 && m.open);
    menuInput(&m, MENU_LEFT);
    CHECK(m.action == MENU_QUIT);
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want != MENU_WANT_QUIT);       /* asks first */
    menuInput(&m, MENU_LEFT);
    menuInput(&m, MENU_RIGHT);
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want != MENU_WANT_QUIT);       /* and again after moving away */
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_QUIT);
    menuInput(&m, MENU_BACK);
    CHECK(!m.open);

    /* QoL and Bugfixes pages */
    menuOpen(&m);
    menuPage(&m, MENU_QOL);
    CHECK(menuRows(MENU_QOL) == 14);
    menuInput(&m, MENU_RIGHT);             /* cutsceneSkip */
    CHECK(m.s.cutsceneSkip == 1);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_RIGHT);             /* encounters: None */
    CHECK(m.s.encounters == 1);
    menuInput(&m, MENU_RIGHT);             /* encounters: More (3x) */
    CHECK(m.s.encounters == 2);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_RIGHT);             /* sharedAp */
    CHECK(m.s.sharedAp == 1);
    menuSelect(&m, 7, 0);
    menuInput(&m, MENU_RIGHT);             /* capture10x */
    CHECK(m.s.capture10x == 1);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_RIGHT);             /* boostDrops */
    CHECK(m.s.boostDrops == 1);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_RIGHT);             /* luluOverdriveFix */
    CHECK(m.s.luluOverdriveFix == 1);

    menuPage(&m, MENU_BUGFIXES);
    CHECK(menuRows(MENU_BUGFIXES) == 14);
    menuInput(&m, MENU_RIGHT);             /* master preset -> Recommended turns all on */
    CHECK(m.s.bugfixes == 1 && m.s.fixBlastPunch == 1 && m.s.fixDeltaAttack == 1 &&
          m.s.fixOpuVran == 1 && m.s.fixMoviePack == 1 && m.s.fixUnderwaterSfx == 1 &&
          m.s.fixMiscBugs == 1 && m.s.fixWidescreenChr == 1 && m.s.fixFpuClamp == 1 &&
          m.s.fixAuronPonytail == 1 && m.s.fixHiddenWeapon == 1 && m.s.fixSeymourWedding == 1 &&
          m.s.fixKimahriPoint == 1 && m.s.fixKimahriHair == 1);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_LEFT);              /* turning off one fix clears master preset */
    CHECK(m.s.fixBlastPunch == 0 && m.s.bugfixes == 0);
    menuInput(&m, MENU_RIGHT);             /* turning it back on restores master preset */
    CHECK(m.s.fixBlastPunch == 1 && m.s.bugfixes == 1);
    menuInput(&m, MENU_UP);
    menuInput(&m, MENU_LEFT);              /* master preset -> Vanilla turns all off */
    CHECK(m.s.bugfixes == 0 && m.s.fixBlastPunch == 0 && m.s.fixMiscBugs == 0 &&
          m.s.fixWidescreenChr == 0 && m.s.fixFpuClamp == 0 && m.s.fixAuronPonytail == 0 &&
          m.s.fixHiddenWeapon == 0 && m.s.fixSeymourWedding == 0 && m.s.fixKimahriPoint == 0 &&
          m.s.fixKimahriHair == 0);

    /* Debug & Blitzball cheats page */
    menuPage(&m, MENU_DEBUG);
    m.debugDiscMask = FFX_DBG_DISC_EVENT_0 | FFX_DBG_DISC_EVENT_1 | FFX_DBG_DISC_EVENT_347 | FFX_DBG_DISC_EVENT_355;
    CHECK(menuRows(MENU_DEBUG) > 11);
    menuInput(&m, MENU_RIGHT);             /* dbgEngineDebug */
    CHECK(m.s.dbgEngineDebug == 1);
    menuSelect(&m, 3, 0);
    menuInput(&m, MENU_RIGHT);             /* dbgBlitzCheats */
    CHECK(m.s.dbgBlitzCheats == 1);
    menuInput(&m, MENU_DOWN);
    menuInput(&m, MENU_RIGHT);             /* dbgInvincible */
    CHECK(m.s.dbgInvincible == 1);
    menuSelect(&m, 11, 0);                 /* Developer Debug Menu (Event 1) */
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_DEBUG && m.wantDebug == FFX_DBG_EVENT_DEV_MENU && !m.open);

    menuOpen(&m);
    menuPage(&m, MENU_DEBUG);
    m.debugDiscMask = FFX_DBG_DISC_EVENT_0 | FFX_DBG_DISC_EVENT_1;
    menuSelect(&m, 24, 0);                 /* Sample Debug (Event 2) — stripped on PAL */
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_NOTHING && m.open);
    m.debugDiscMask |= FFX_DBG_DISC_EVENT_2;
    menuInput(&m, MENU_CONFIRM);           /* Available when present on a non-PAL/beta disc */
    CHECK(m.want == MENU_WANT_DEBUG && m.wantDebug == FFX_DBG_EVENT_SAMPLE && !m.open);
}

static void binding(void)
{
    enum { CROSS = 6, CIRCLE = 5, CROSS_ROW = 6 };
    Menu m = { .s = settingsDefaults };
    MenuRow r;

    menuOpen(&m);
    menuPage(&m, MENU_CONTROLS);
    /* Button prompts row: Auto defaults to Keyboard when no gamepad is detected */
    CHECK(menuPromptStyle(&m) == PROMPTS_KEYBOARD);
    CHECK(strstr(menuFooter(&m), "Enter confirm") != 0);
    m.detectedPrompts = PROMPTS_PLAYSTATION;
    CHECK(menuPromptStyle(&m) == PROMPTS_PLAYSTATION);
    CHECK(strstr(menuFooter(&m), "Cross confirm") != 0);
    menuInput(&m, MENU_RIGHT);                           /* PlayStation */
    CHECK(m.s.buttonPrompts == PROMPTS_PLAYSTATION);
    menuInput(&m, MENU_RIGHT);                           /* Xbox */
    CHECK(m.s.buttonPrompts == PROMPTS_XBOX && menuPromptStyle(&m) == PROMPTS_XBOX);
    CHECK(strstr(menuFooter(&m), "A confirm") != 0);
    menuSelect(&m, CROSS_ROW, 0);
    menuRow(&m, CROSS_ROW, &r);
    CHECK(!strcmp(r.label, "Cross") && strstr(r.value, "/ A") != 0);
    menuSelect(&m, 0, 0);
    menuInput(&m, MENU_RIGHT);                           /* Nintendo */
    CHECK(m.s.buttonPrompts == PROMPTS_NINTENDO && strstr(menuFooter(&m), "B confirm") != 0);
    menuInput(&m, MENU_RIGHT);                           /* Keyboard */
    CHECK(m.s.buttonPrompts == PROMPTS_KEYBOARD && strstr(menuFooter(&m), "Enter confirm") != 0);
    menuInput(&m, MENU_RIGHT);                           /* wraps back to Auto */
    CHECK(m.s.buttonPrompts == PROMPTS_AUTO);

    menuSelect(&m, CROSS_ROW, 0);
    menuRow(&m, CROSS_ROW, &r);
    CHECK(!strcmp(r.label, "Cross"));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_P));             /* not asked for */
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.capturing);
    menuInput(&m, MENU_DOWN);
    CHECK(m.capturing && m.row == CROSS_ROW);
    CHECK(!menuBindKey(&m, SDL_SCANCODE_ESCAPE));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F4));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F6));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F7));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F8));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F9));
    CHECK(!menuBindKey(&m, SDL_SCANCODE_F10));
    CHECK(menuBindKey(&m, SDL_SCANCODE_P) && !m.capturing);
    CHECK(m.s.keys[CROSS] == SDL_SCANCODE_P);
    menuInput(&m, MENU_CONFIRM);
    CHECK(menuBindKey(&m, SDL_SCANCODE_C));              /* Circle's: they swap */
    CHECK(m.s.keys[CROSS] == SDL_SCANCODE_C && m.s.keys[CIRCLE] == SDL_SCANCODE_P);
    menuInput(&m, MENU_CONFIRM);
    CHECK(menuBindPad(&m, PAD_LEFT_TRIGGER));
    CHECK(m.s.pads[CROSS] == PAD_LEFT_TRIGGER && m.s.pads[0] == SDL_GAMEPAD_BUTTON_SOUTH);
    menuInput(&m, MENU_CLEAR);
    CHECK(m.s.keys[CROSS] == SDL_SCANCODE_X && m.s.pads[CROSS] == SDL_GAMEPAD_BUTTON_SOUTH && m.s.pads[0] == PAD_LEFT_TRIGGER);
    menuInput(&m, MENU_CONFIRM);
    menuInput(&m, MENU_BACK);
    CHECK(m.open && !m.capturing);

    /* Dedicated Soft reset row at the end of Controls: unbound by default, supports key & pad, Delete clears */
    menuSelect(&m, menuRows(MENU_CONTROLS) - 1, 0);
    menuRow(&m, m.row, &r);
    CHECK(!strcmp(r.label, "Soft reset") && !strcmp(r.value, "None / None"));
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.capturing && menuBindKey(&m, SDL_SCANCODE_R) && !m.capturing);
    CHECK(m.s.softResetKey == SDL_SCANCODE_R);
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.capturing && menuBindPad(&m, SDL_GAMEPAD_BUTTON_LEFT_STICK) && !m.capturing);
    CHECK(m.s.softResetPad == SDL_GAMEPAD_BUTTON_LEFT_STICK);
    menuInput(&m, MENU_CLEAR);
    CHECK(m.s.softResetKey == SDL_SCANCODE_UNKNOWN && m.s.softResetPad == PAD_UNBOUND);

    /* Update available banner row on Graphics page opens GitHub release URL */
    menuPage(&m, MENU_GRAPHICS);
    CHECK(menuRowCount(&m) == menuRows(MENU_GRAPHICS));
    strcpy(m.updateTag, "0.3.3-alpha");
    CHECK(menuRowCount(&m) == menuRows(MENU_GRAPHICS) + 1);
    menuSelect(&m, menuRows(MENU_GRAPHICS), 0);
    menuRow(&m, m.row, &r);
    CHECK(!strcmp(r.label, "Update") && r.kind == MENU_ROW_OPEN);
    CHECK(!strcmp(r.value, "Open the page of 0.3.3-alpha"));
    m.updateCan = 1;
    menuRow(&m, m.row, &r);
    CHECK(!strcmp(r.value, "Install 0.3.3-alpha"));
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_UPDATE);

    /* While it works and afterwards another confirm does nothing; after a failure it opens the page. */
    m.want = MENU_WANT_NOTHING;
    m.updateState = UPDATE_DOWNLOADING;
    m.updatePercent = 42;
    menuRow(&m, m.row, &r);
    CHECK(!strcmp(r.value, "Downloading 42%"));
    menuInput(&m, MENU_CONFIRM);
    m.updateState = UPDATE_INSTALLING;
    menuInput(&m, MENU_CONFIRM);
    m.updateState = UPDATE_INSTALLED;
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_NOTHING && *m.status);
    m.updateState = UPDATE_FAILED;
    strcpy(m.updateWhy, "The download is damaged.");
    menuRow(&m, m.row, &r);
    CHECK(!strcmp(r.help, m.updateWhy));
    menuInput(&m, MENU_CONFIRM);
    CHECK(m.want == MENU_WANT_UPDATE);
}

static void file(void)
{
    const char *path = "test_menu.ini";
    Settings a = settingsDefaults, b = settingsDefaults;
    SDL_IOStream *f;

    a.fullscreen = 1, a.aspect = 3, a.resolution = 4, a.fpsCap = FPS_120, a.interpolate = 1, a.volume = 7, a.speed = 5, a.pal60 = 1,
    a.checkUpdates = 0, a.lastUpdateCheck = 1767225600,
    strcpy(a.lastUpdateTag, "v0.3.3-alpha"),
    a.buttonPrompts = PROMPTS_XBOX,
    a.cutsceneSkip = 1, a.encounters = 2, a.sharedAp = 1, a.alwaysSensor = 1, a.autosave = 1,
    a.fastSphereGrid = 1, a.lightningHud = 1, a.capture10x = 1, a.boostDrops = 1, a.luluOverdriveFix = 1,
    a.forceHighPoly = 1, a.autoBattle = 1, a.bugfixes = 1, a.fixBlastPunch = 1, a.fixDeltaAttack = 1,
    a.fixOpuVran = 1, a.fixMoviePack = 1, a.fixUnderwaterSfx = 1, a.fixMiscBugs = 1,
    a.fixWidescreenChr = 1, a.fixFpuClamp = 1, a.fixAuronPonytail = 1, a.fixHiddenWeapon = 1, a.fixSeymourWedding = 1, a.fixKimahriPoint = 1, a.fixKimahriHair = 1,
    a.dbgEngineDebug = 1, a.dbgEffectDebug = 1, a.dbgMenuDebugHud = 1,
    a.dbgBlitzCheats = 1, a.dbgInvincible = 1, a.dbgFreeMp = 1, a.dbgAlwaysCrit = 1,
    a.dbgFixedDamage = 2, a.dbgApGil100x = 1, a.dbgRareSteal = 1, a.dbgFirstStrike = 1,
    a.keys[3] = SDL_SCANCODE_P, a.pads[1] = SDL_GAMEPAD_BUTTON_GUIDE,
    a.softResetKey = SDL_SCANCODE_R, a.softResetPad = SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    strcpy(a.disc, "/tmp/With spaces = and \xC5\x82/game.iso");
    CHECK(settingsSave(&a, path) == 0);
    CHECK(settingsLoad(&b, path) == 0);
    CHECK(!memcmp(&a, &b, sizeof(a)));
    f = SDL_IOFromFile(path, "wb");
    SDL_IOprintf(f, "volume = 900\nvsync = -1\nspeed = x\nkey Cross = 41\npad Cross = 77\nunknown = 3\nmute = 1\r\nno sense");
    SDL_CloseIO(f);
    b = settingsDefaults;
    CHECK(settingsLoad(&b, path) == 0);
    CHECK(b.mute == 1);
    b.mute = 0;
    CHECK(!memcmp(&b, &settingsDefaults, sizeof(b)));
    SDL_RemovePath(path);
    CHECK(settingsLoad(&b, path) != 0);
}

/* The mouse finds each thing in windows of any shape, and painting stays inside of them. */
static void places(void)
{
    static const int sizes[][2] = { { 1280, 960 }, { 1920, 1080 }, { 640, 480 }, { 500, 900 }, { 2560, 1080 }, { 64, 48 }, { 1, 1 } };
    MenuImage image = { 0 };
    size_t i;
    int page, x, y;

    for (i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        int w = sizes[i][0], h = sizes[i][1];

        CHECK(menuImageSize(&image, w, h) == 0);
        for (page = 0; page < MENU_PAGES; page++) {
            Menu m = { .s = settingsDefaults };
            int found = 0, tabs = 0, buttons = 0;

            menuOpen(&m);
            menuPage(&m, page);
            menuPaint(&image, &m);
            if (w < 500) {
                continue;
            }
            for (y = 0; y < h; y += 4) {
                for (x = 0; x < w; x += 4) {
                    MenuPlace at = menuAt(&image, &m, (float)x, (float)y);

                    found |= at.what == MENU_AT_ROW ? 1 << at.index : 0;
                    tabs |= at.what == MENU_AT_PAGE ? 1 << at.index : 0;
                    buttons |= at.what == MENU_AT_ACTION ? 1 << at.index : 0;
                }
            }
            x = menuRows(page) < MENU_VISIBLE ? menuRows(page) : MENU_VISIBLE;
            CHECK(found == (1 << x) - 1 && tabs == (1 << MENU_PAGES) - 1 && buttons == (1 << MENU_ACTIONS) - 1);
        }
    }
    SDL_free(0);
}

static void pictures(const char *folder)
{
    static const int sizes[][2] = { { 1280, 960 }, { 1920, 1080 } };
    MenuImage image = { 0 };
    Menu m = { .s = settingsDefaults, .disc = "/games/Final Fantasy X (Europe).iso", .card = "card" };
    char path[1024];
    int page, i;

    menuOpen(&m);
    for (i = 0; i < 2; i++) {
        for (page = 0; page < MENU_PAGES; page++) {
            Uint64 start;

            menuPage(&m, page);
            menuSelect(&m, 1, 0);
            CHECK(menuImageSize(&image, sizes[i][0], sizes[i][1]) == 0);
            start = SDL_GetTicksNS();
            menuPaint(&image, &m);
            printf("%d x %d page %d: %.1f ms\n", image.width, image.height, page, (double)(SDL_GetTicksNS() - start) / 1e6);
            snprintf(path, sizeof(path), "%s/menu-%d-%d.png", folder, sizes[i][0], page);
            CHECK(pngWritePixels(path, image.pixels, image.width, image.height, image.width) == 0);
        }
    }
}

int main(int argc, char **argv)
{
    moving();
    binding();
    file();
    places();
    if (argc > 1) {
        pictures(argv[1]);
    }
    puts(s_Failed ? "failed" : "passed");
    return s_Failed != 0;
}
