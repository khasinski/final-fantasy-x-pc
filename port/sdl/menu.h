#ifndef FFX_MENU_H
#define FFX_MENU_H

/* The Escape menu in three parts: what it holds and how it reacts (menu_model.c), what it looks like (menu_paint.c), and its
 * place in the window (menu.c). The first two know neither the window nor the GPU; tests/menu.c exercises them. */
#include "settings.h"
#include <stdint.h>

enum { MENU_GRAPHICS, MENU_CONTROLS, MENU_AUDIO, MENU_GAME, MENU_QOL, MENU_BUGFIXES, MENU_DEBUG, MENU_DISC, MENU_PAGES };
enum { MENU_VISIBLE = 8 };                      /* rows on the screen; more scroll */
enum { MENU_DEFAULTS, MENU_RESUME, MENU_QUIT, MENU_ACTIONS };      /* the three buttons below the rows */
typedef enum MenuInput {
    MENU_UP, MENU_DOWN, MENU_LEFT, MENU_RIGHT, MENU_PREVIOUS, MENU_NEXT, MENU_CONFIRM, MENU_BACK, MENU_CLEAR
} MenuInput;
enum { MENU_WANT_NOTHING, MENU_WANT_DISC, MENU_WANT_CARD, MENU_WANT_EDITOR, MENU_WANT_DEBUG, MENU_WANT_UPDATE, MENU_WANT_QUIT };
enum { MENU_ROW_SWITCH, MENU_ROW_STEP, MENU_ROW_BIND, MENU_ROW_OPEN };

typedef struct Menu {
    Settings s;                 /* what the game runs with */
    int open, page, row;        /* row: from the number of rows on, the buttons */
    int action, scroll;
    int capturing;              /* the selected row waits for a key or a button */
    int dirty;                  /* must be painted again */
    int changed;                /* s changed since menu.c looked */
    int want;                   /* MENU_WANT_*, for menu.c */
    int wantDebug;              /* FfxDebugAction, when want == MENU_WANT_DEBUG */
    unsigned int debugDiscMask; /* FFX_DBG_DISC_EVENT_* bitmask of events on the loaded disc */
    int sureToQuit;
    int detectedPrompts;        /* PROMPTS_PLAYSTATION / XBOX / NINTENDO / KEYBOARD from active gamepad */
    char status[160];           /* stands in place of the row's help until the next move */
    const char *disc, *card;    /* in use now; card may be 0 */
    int editor;                 /* the save editor lies next to the game */
    int updateState, updatePercent, updateCan;      /* UPDATE_* of update_install.h; can it be installed from here? */
    char updateWhy[160];        /* when it failed */
    char updateTag[64];         /* non-empty when a newer GitHub release tag is available */
} Menu;

typedef struct MenuRow {
    const char *label, *help;
    int kind;
    const char *value;
    const char *choices[2];     /* MENU_ROW_SWITCH */
    int chosen;
} MenuRow;

void menuOpen(Menu *m);
int menuRows(int page);
int menuRowCount(const Menu *m);
const char *menuPageName(int page);
const char *menuActionName(int action);
void menuRow(const Menu *m, int row, MenuRow *out);      /* the texts are valid until the next call */
const char *menuHelp(const Menu *m);
int menuPromptStyle(const Menu *m);
const char *menuFooter(const Menu *m);
void menuInput(Menu *m, MenuInput input);
void menuPage(Menu *m, int page);
void menuSelect(Menu *m, int row, int action);
void menuScroll(Menu *m, int rows);
/* While capturing. 0 if the row cannot have it */
int menuBindKey(Menu *m, int scancode);
int menuBindPad(Menu *m, int button);
void menuStatus(Menu *m, const char *text);

/* ---- menu_paint.c ---- */
typedef struct MenuImage {
    uint32_t *pixels;           /* 0xAABBGGRR */
    int width, height;
} MenuImage;
int menuImageSize(MenuImage *image, int width, int height);      /* 0 on success */
void menuPaint(MenuImage *image, const Menu *m);
void menuPaintLabel(MenuImage *image, const char *text);         /* a brush stroke with a text: the frame counter */
/* What is at a place of the picture */
enum { MENU_AT_NOTHING, MENU_AT_ROW, MENU_AT_ACTION, MENU_AT_PAGE };
typedef struct MenuPlace {
    int what, index;
    int side;                   /* in a row: -1 left half of the value, 1 right half, 0 the label */
} MenuPlace;
MenuPlace menuAt(const MenuImage *image, const Menu *m, float x, float y);

#endif
