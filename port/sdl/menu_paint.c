/* The Escape menu in the style of the game's Config screen: brush strokes, black fields, an orange stroke under what is chosen.
 * Everything is drawn here; nothing comes from the disc. The picture is opaque. Measures are those of a screen of 1280 x 960. */
#include "menu.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb_truetype.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#include "../third_party/ibm_plex_sans.ttf.inc"

enum { WIDTH = 1280, HEIGHT = 960, ROW_TOP = 200, ROW_STEP = 70, ROW_HEIGHT = 56, LABEL_END = 410, VALUE_LEFT = 462, VALUE_RIGHT = 1170,
       VALUE_MIDDLE = 780, VALUE_ONE = 640, VALUE_TWO = 920, TAB_TOP = 94, TAB_HEIGHT = 56, TAB_LEFT = 136, TAB_GAP = 26,
       BUTTON_TOP = 834, BUTTON_WIDTH = 340, BUTTON_STEP = 380, BUTTON_HEIGHT = 52, TEXT = 30 };

typedef struct Color {
    float r, g, b;
} Color;

static const Color s_White = { .96f, .96f, .96f }, s_Grey = { .82f, .82f, .84f }, s_Black = { .06f, .06f, .07f },
                   s_Navy = { .16f, .16f, .36f }, s_Gold = { .98f, .76f, .15f };

/* A picture with its scale and dynamic widescreen layout (expands smoothly from 4:3 to 16:9 / 21:9). */
typedef struct Painter {
    MenuImage *image;
    float unit, left, top, width;
    float labelEnd, valueLeft, valueRight, valueMiddle, valueOne, valueTwo;
    float tabLeft, tabGap, scrollX;
    float buttonLeft, buttonWidth, buttonStep;
} Painter;

static Painter painter(MenuImage *image)
{
    Painter p = { .image = image };
    float across = (float)image->width / WIDTH, down = (float)image->height / HEIGHT;
    float extra;

    p.unit = across < down ? across : down;
    p.width = p.unit > 0 ? (float)image->width / p.unit : (float)WIDTH;
    if (p.width < WIDTH) p.width = WIDTH;
    if (p.width > 2280.0f) p.width = 2280.0f;
    p.left = floorf((image->width - p.width * p.unit) / 2);
    p.top = floorf((image->height - HEIGHT * p.unit) / 2);

    extra = p.width - WIDTH;
    p.labelEnd = LABEL_END + extra * 0.25f;
    p.valueLeft = VALUE_LEFT + extra * 0.25f;
    p.valueRight = p.width - 110.0f;
    p.valueMiddle = (p.valueLeft + p.valueRight) * 0.5f - 36.0f;
    p.valueOne = p.valueMiddle - 140.0f;
    p.valueTwo = p.valueMiddle + 140.0f;
    p.tabLeft = TAB_LEFT + extra * 0.08f;
    p.tabGap = TAB_GAP + extra * 0.03f;
    p.scrollX = p.width - 88.0f;
    p.buttonWidth = BUTTON_WIDTH + extra * 0.12f;
    p.buttonLeft = 60.0f;
    p.buttonStep = (p.scrollX - 24.0f - p.buttonLeft - p.buttonWidth) / (float)(MENU_ACTIONS - 1);
    return p;
}

int menuImageSize(MenuImage *image, int width, int height)
{
    uint32_t *pixels;

    if (image->pixels && image->width == width && image->height == height) {
        return 0;
    }
    pixels = realloc(image->pixels, (size_t)width * height * 4);
    if (!pixels) {
        return -1;
    }
    image->pixels = pixels;
    image->width = width;
    image->height = height;
    return 0;
}

/* ---- pixels ---- */

static float clamp(float v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

static uint32_t pack(Color c)
{
    return 0xFF000000u | (uint32_t)(clamp(c.b) * 255 + .5f) << 16 | (uint32_t)(clamp(c.g) * 255 + .5f) << 8 | (uint32_t)(clamp(c.r) * 255 + .5f);
}

static Color mix(Color a, Color b, float t)
{
    return (Color){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}

static void blend(MenuImage *image, int x, int y, uint32_t color, float cover)
{
    uint32_t *p, a, i, out = 0xFF000000u;

    if (x < 0 || y < 0 || x >= image->width || y >= image->height || cover <= 0) {
        return;
    }
    p = &image->pixels[(size_t)y * image->width + x];
    a = (uint32_t)(clamp(cover) * 256);
    for (i = 0; i < 24; i += 8) {
        out |= ((*p >> i & 255) * (256 - a) + (color >> i & 255) * a) >> 8 << i;
    }
    *p = out;
}

static float noise(int n)      /* -1 to 1 */
{
    unsigned u = (unsigned)n;

    u = u << 13 ^ u;
    return 1 - (float)((u * (u * u * 15731u + 789221u) + 1376312589u) & 0x7FFFFFFF) / 1073741824.0f;
}

static float rag(float y, int seed)
{
    int i = (int)floorf(y);
    float f = y - (float)i;

    return noise(i + seed * 977) * (1 - f) + noise(i + 1 + seed * 977) * f;
}

/* ---- strokes, in units ---- */

/* A band from x to x + w whose colour runs from a to b. tornLeft and tornRight say how far its ends are frayed; both lie around the
 * band's end. The fringe depends on the place in the picture only, so it does not move when the menu is painted again. */
static void stroke(const Painter *p, float x, float y, float w, float h, Color a, Color b, float tornLeft, float tornRight, int seed)
{
    MenuImage *image = p->image;
    int x0 = (int)(p->left + (x - tornLeft) * p->unit), x1 = (int)(p->left + (x + w + tornRight) * p->unit);
    int y0 = (int)(p->top + y * p->unit + .5f), y1 = (int)(p->top + (y + h) * p->unit + .5f);
    int i, j;

    if (x <= 0 && tornLeft == 0) {
        x0 = 0;                          /* bands that begin at the edge do so in a wide window too */
    }
    if (x + w >= p->width - 1.0f && tornRight == 0) {
        x1 = image->width;
    }
    x0 = x0 < 0 ? 0 : x0;
    x1 = x1 > image->width ? image->width : x1;
    for (j = y0 < 0 ? 0 : y0; j < y1 && j < image->height; j++) {
        float line = (float)(j - y0) / p->unit;
        float ragged = .65f * rag(line / 3, seed) + .35f * rag(line / 7, seed + 5);
        float right = w - tornRight * .6f + ragged * tornRight * .8f, left = tornLeft * .2f + ragged * tornLeft * .6f;
        int dryRight = rag(line / 1.6f, seed + 9) > .15f, dryLeft = rag(line / 1.6f, seed + 19) > .2f;

        for (i = x0; i < x1; i++) {
            float at = ((float)i + .5f - p->left) / p->unit - x, cover = 1;
            uint32_t color = pack(mix(a, b, clamp(at / w)));

            if (tornRight > 0 && at > right) {
                cover = dryRight && at < right + tornRight * .7f ? .75f : 1 - (at - right) / (tornRight * .1f);
            } else if (tornLeft > 0 && at < left) {
                cover = dryLeft && at > left - tornLeft * .7f ? .75f : 1 - (left - at) / (tornLeft * .1f);
            }
            if (cover >= 1) {
                image->pixels[(size_t)j * image->width + i] = color;
            } else {
                blend(image, i, j, color, cover);
            }
        }
    }
}

static void fill(const Painter *p, float x, float y, float w, float h, Color c)
{
    stroke(p, x, y, w, h, c, c, 0, 0, 0);
}

/* A triangle with its base at x and its point to the right (1) or left (-1). `shade` darkens it downwards. */
static void triangle(const Painter *p, float x, float y, float size, int direction, Color c, float shade)
{
    float u = p->unit, half = size * u, length = size * 1.75f * u, cx = p->left + x * u, cy = p->top + y * u;
    int i, j;

    for (j = (int)floorf(-half); j <= (int)half; j++) {
        Color line = mix(c, (Color){ 0, 0, 0 }, shade * ((float)j / half + 1) / 2);

        for (i = 0; i < (int)length; i++) {
            float reach = half * (1 - (float)i / length);

            blend(p->image, (int)(cx + (float)(direction * i)), (int)(cy + (float)j), pack(line), reach - fabsf((float)j) + .5f);
        }
    }
}

/* The game's cursor: a silver arrow in a golden ring */
static void cursor(const Painter *p, float x, float y)
{
    float u = p->unit, cx = p->left + x * u, cy = p->top + y * u;
    int reach = (int)(26 * u), i, j;

    for (j = -reach; j <= reach; j++) {
        for (i = -reach; i <= reach; i++) {
            float at = sqrtf((float)(i * i + j * j)) / u, grain = noise((int)((float)i / u) * 31 + (int)((float)j / u) * 57);

            blend(p->image, (int)cx + i, (int)cy + j, pack((Color){ .98f, .76f + .1f * grain, .12f }), (1 - fabsf(at - 17) / 7) * 1.6f);
        }
    }
    triangle(p, x - 13, y, 17, 1, (Color){ .08f, .07f, .1f }, 0);
    triangle(p, x - 10, y, 12.5f, 1, (Color){ .97f, .97f, .98f }, .55f);
}

/* ---- text ---- */

typedef enum Align { LEFT, CENTRE, RIGHT } Align;

static stbtt_fontinfo *font(void)
{
    static stbtt_fontinfo info;
    static int ready;

    if (!ready) {
        ready = stbtt_InitFont(&info, ibm_plex_sans_ttf, 0) ? 1 : -1;
    }
    return ready > 0 ? &info : 0;
}

static float textWidth(const char *text, float size)
{
    int advance, bearing, sum = 0;
    Uint32 c;

    if (!font()) {
        return 0;
    }
    while ((c = SDL_StepUTF8(&text, 0)) != 0) {
        stbtt_GetCodepointHMetrics(font(), (int)c, &advance, &bearing);
        sum += advance;
    }
    return (float)sum * stbtt_ScaleForMappingEmToPixels(font(), size);
}

/* Slightly bold with a hard shadow, as the game writes. y is the base line. A text wider than `most` is cut short. */
static void text(const Painter *p, float x, float y, float size, const char *string, Color c, Align align, float most)
{
    static const float copies[4][2] = { { .09f, .09f }, { .05f, .05f }, { 0, 0 }, { .03f, 0 } };
    float em = size * p->unit, scale, px, py;
    char cut[256];
    int copy, advance, bearing;
    size_t n;

    if (!font()) {
        return;
    }
    SDL_strlcpy(cut, string, sizeof(cut));
    for (n = strlen(cut); n && most > 0 && textWidth(cut, size) > most;) {
        for (n--; n && ((unsigned char)string[n] & 0xC0) == 0x80; n--) {
        }
        SDL_strlcpy(cut + n, "...", sizeof(cut) - n);
    }
    scale = stbtt_ScaleForMappingEmToPixels(font(), em);
    px = p->left + x * p->unit - (align == LEFT ? 0 : align == CENTRE ? textWidth(cut, em) / 2 : textWidth(cut, em));
    py = p->top + y * p->unit;
    for (copy = 0; copy < 4; copy++) {
        uint32_t color = copy < 2 ? 0xFF000000u : pack(c);
        const char *at = cut;
        float pen = px + copies[copy][0] * em;
        Uint32 code;

        while ((code = SDL_StepUTF8(&at, 0)) != 0) {
            int w, h, ox, oy, i, j;
            unsigned char *glyph = stbtt_GetCodepointBitmap(font(), scale, scale, (int)code, &w, &h, &ox, &oy);

            for (j = 0; glyph && j < h; j++) {
                for (i = 0; i < w; i++) {
                    blend(p->image, (int)(pen + .5f) + ox + i, (int)(py + copies[copy][1] * em + .5f) + oy + j, color,
                          (float)glyph[j * w + i] / 255 * (copy < 2 ? .85f : 1));
                }
            }
            stbtt_FreeBitmap(glyph, 0);
            stbtt_GetCodepointHMetrics(font(), (int)code, &advance, &bearing);
            pen += (float)advance * scale;
        }
    }
}

/* ---- the menu ---- */

static void underline(const Painter *p, float x, float y, float w, int seed)
{
    stroke(p, x, y, w, 14, (Color){ .80f, .38f, .05f }, (Color){ .72f, .33f, .04f }, 6, 14, seed);
}

static void background(const Painter *p)
{
    MenuImage *image = p->image;
    int x, y;
    float invW = image->width > 1 ? 1.0f / (float)(image->width - 1) : 0.0f;
    float invH = image->height > 1 ? 1.0f / (float)(image->height - 1) : 0.0f;

    for (y = 0; y < image->height; y++) {
        float ty = (float)y * invH;
        Color leftCol = mix((Color){ .34f, .60f, .76f }, (Color){ .22f, .36f, .52f }, ty);
        Color rightCol = mix((Color){ .68f, .72f, .54f }, (Color){ .38f, .46f, .44f }, ty);
        uint32_t *dst = image->pixels + (size_t)y * image->width;
        for (x = 0; x < image->width; x++) {
            dst[x] = pack(mix(leftCol, rightCol, (float)x * invW));
        }
    }
}

static void row(const Painter *p, const Menu *m, int index, float y)
{
    MenuRow r;
    int selected = index == m->row;
    float base = y + 38, most = (p->valueRight - p->valueLeft) - 160.0f;
    Color labelA = selected ? (Color){ .54f, .46f, .78f } : (Color){ .42f, .40f, .64f };
    Color labelB = selected ? (Color){ .38f, .26f, .52f } : (Color){ .28f, .19f, .37f };
    Color valBg  = selected ? (Color){ .11f, .11f, .16f } : s_Black;

    menuRow(m, index, &r);
    stroke(p, 0, y + ROW_HEIGHT - 1, p->labelEnd - 10, 5, (Color){ .14f, .22f, .28f }, (Color){ .18f, .26f, .30f }, 0, 40, 40 + index);
    stroke(p, 0, y, p->labelEnd, ROW_HEIGHT, labelA, labelB, 0, 60, 20 + index);
    stroke(p, p->valueLeft, y + 3, p->valueRight - p->valueLeft, ROW_HEIGHT - 4, valBg, valBg, 18, 0, 60 + index);
    if (selected) {
        fill(p, p->valueLeft - 14, y + 3, 5, ROW_HEIGHT - 4, s_Gold);
    }
    text(p, 100, base, TEXT, r.label, selected ? s_Gold : s_White, LEFT, p->labelEnd - 120.0f);
    if (r.kind == MENU_ROW_SWITCH) {
        float x = r.chosen ? p->valueTwo : p->valueOne, w = textWidth(r.choices[r.chosen], TEXT);

        underline(p, x - w / 2, y + 40, w, 80 + index);
        text(p, p->valueOne, base - 1, TEXT, r.choices[0], s_White, CENTRE, 0);
        text(p, p->valueTwo, base - 1, TEXT, r.choices[1], s_White, CENTRE, 0);
    } else {
        if (r.kind == MENU_ROW_STEP) {
            Color arrow = selected ? s_Gold : (Color){ .6f, .6f, .62f };
            float spread = 190.0f + (p->width - WIDTH) * 0.12f;

            triangle(p, p->valueMiddle - spread, y + 29, 9, -1, arrow, 0);
            triangle(p, p->valueMiddle + spread, y + 29, 9, 1, arrow, 0);
            most = spread * 2.0f - 60.0f;
        } else {
            most = (p->valueRight - p->valueLeft) - 100.0f;
        }
        text(p, p->valueMiddle + (r.kind == MENU_ROW_STEP ? 0 : 36), base - 1, TEXT, r.value,
             m->capturing && selected ? s_Gold : s_White, CENTRE, most);
    }
    if (selected) {
        cursor(p, 58, y + ROW_HEIGHT / 2);
    }
}

void menuPaint(MenuImage *image, const Menu *m)
{
    Painter p = painter(image);
    int rows = menuRowCount(m), i;
    float x = p.tabLeft;

    background(&p);
    fill(&p, 0, 0, p.width, 26, (Color){ .97f, .75f, .28f });
    stroke(&p, 0, 17, p.width - 110, 62, s_Black, s_Black, 0, 110, 4);
    text(&p, 34, 16, 20, "HELP", (Color){ .35f, .85f, .72f }, LEFT, 0);
    text(&p, 80, 60, 29, menuHelp(m), s_White, LEFT, p.width - 230);

    stroke(&p, p.tabLeft - 6, TAB_TOP, p.width - (p.tabLeft - 6) - 60, TAB_HEIGHT, (Color){ .12f, .12f, .13f }, (Color){ .12f, .12f, .13f }, 26, 0, 6);
    for (i = 0; i < MENU_PAGES; i++) {
        float w = textWidth(menuPageName(i), 27);

        if (i == m->page) {
            underline(&p, x + 2, 133, w * .9f, 8 + i);
        }
        text(&p, x, 131, 27, menuPageName(i), i == m->page ? s_White : s_Grey, LEFT, 0);
        x += w + p.tabGap;
    }
    fill(&p, 0, 162, p.width, 22, s_Navy);
    stroke(&p, p.scrollX, 162, 34, HEIGHT - 162, s_Navy, s_Navy, 0, 0, 0);
    if (rows > MENU_VISIBLE) {
        float height = MENU_VISIBLE * ROW_STEP - 14, part = height / (float)rows;
        float thumbH = part * MENU_VISIBLE;
        float maxScroll = (float)(rows - MENU_VISIBLE);
        float thumbY;

        if (thumbH < 44.0f) {
            thumbH = 44.0f;
        }
        thumbY = ROW_TOP + (height - thumbH) * ((float)m->scroll / maxScroll);
        /* High-contrast scrollbar track & gold thumb so scrollable lists are immediately obvious */
        stroke(&p, p.scrollX + 4, ROW_TOP - 2, 26, height + 4, (Color){ .34f, .44f, .64f }, (Color){ .04f, .05f, .10f }, 8, 0, 2);
        stroke(&p, p.scrollX + 7, thumbY, 20, thumbH, s_White, s_Gold, 6, 0, 1);
        if (m->scroll > 0) {
            text(&p, p.scrollX + 17, ROW_TOP - 10, 18, "^", s_Gold, CENTRE, 0);
        }
        if (m->scroll < rows - MENU_VISIBLE) {
            text(&p, p.scrollX + 17, ROW_TOP + height + 20, 18, "v", s_Gold, CENTRE, 0);
        }
    }
    for (i = 0; i < MENU_VISIBLE && m->scroll + i < rows; i++) {
        row(&p, m, m->scroll + i, (float)(ROW_TOP + i * ROW_STEP));
    }
    for (i = 0; i < MENU_ACTIONS; i++) {
        int selected = m->row >= rows && m->action == i;
        float left = p.buttonLeft + (float)i * p.buttonStep;
        Color btnA = selected ? (Color){ .44f, .32f, .68f } : (Color){ .28f, .20f, .48f };
        Color btnB = selected ? (Color){ .52f, .38f, .70f } : (Color){ .36f, .26f, .52f };

        stroke(&p, left, BUTTON_TOP, p.buttonWidth, BUTTON_HEIGHT, btnA, btnB, 14, 0, 95 + i);
        text(&p, left + 48, BUTTON_TOP + 36, 28, menuActionName(i), i == MENU_QUIT ? (Color){ 1, .66f, .58f } : (selected ? s_Gold : s_White), LEFT, 0);
        if (selected) {
            cursor(&p, left + 14, BUTTON_TOP + BUTTON_HEIGHT / 2);
        }
    }
    fill(&p, 0, HEIGHT - 56, p.width, 2, (Color){ .72f, .56f, .18f });
    fill(&p, 0, HEIGHT - 54, p.width, 54, s_Black);
    text(&p, 34, HEIGHT - 19, 23, menuFooter(m), (Color){ .82f, .84f, .88f }, LEFT, p.width - 60);
}

void menuPaintLabel(MenuImage *image, const char *string)
{
    Painter p = { .image = image, .unit = (float)image->height / 40, .left = 0, .top = 0, .width = (float)image->width / ((float)image->height / 40) };

    fill(&p, 0, 0, p.width, 40, s_Black);
    text(&p, p.width / 2, 28, 24, string, s_White, CENTRE, 0);
}

MenuPlace menuAt(const MenuImage *image, const Menu *m, float px, float py)
{
    Painter p = painter((MenuImage *)image);
    MenuPlace place = { MENU_AT_NOTHING, 0, 0 };
    float x = (px - p.left) / p.unit, y = (py - p.top) / p.unit, at = p.tabLeft;
    int i;

    if (y >= TAB_TOP && y < TAB_TOP + TAB_HEIGHT) {
        for (i = 0; i < MENU_PAGES; i++) {
            float w = textWidth(menuPageName(i), 27);

            if (x >= at - p.tabGap / 2 && x < at + w + p.tabGap / 2) {
                place.what = MENU_AT_PAGE;
                place.index = i;
            }
            at += w + p.tabGap;
        }
    } else if (y >= ROW_TOP && y < ROW_TOP + MENU_VISIBLE * ROW_STEP && x < p.valueRight) {
        i = m->scroll + (int)(y - ROW_TOP) / ROW_STEP;
        if (i < menuRowCount(m)) {
            place.what = MENU_AT_ROW;
            place.index = i;
            place.side = x < p.valueLeft ? 0 : x < p.valueMiddle ? -1 : 1;
        }
    } else if (y >= BUTTON_TOP && y < BUTTON_TOP + BUTTON_HEIGHT && x >= p.buttonLeft - 14) {
        i = (int)((x - (p.buttonLeft - 14)) / p.buttonStep);
        if (i >= 0 && i < MENU_ACTIONS && x - (p.buttonLeft - 14) - (float)i * p.buttonStep < p.buttonWidth + 14) {
            place.what = MENU_AT_ACTION;
            place.index = i;
        }
    }
    return place;
}
