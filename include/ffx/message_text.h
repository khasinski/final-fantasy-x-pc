#ifndef FFX_MESSAGE_TEXT_H
#define FFX_MESSAGE_TEXT_H

/* Steps that the functions drawing a message text have in common (to_mes_font.c, to_text_packet.c, mes_draw.c, mes_plain.c).
 * How they were divided in the original is not known, only that the text is the same. */

#include "ffx/menu_caption.h"
#include "ffx/message_codes.h"

/* Bits of g_TOAlbhedFlg, one for each letter whose primer has been found */
enum { ALBHED_PRIMER_COUNT = 26, ALBHED_PRIMERS_ALL = 0x3FFFFFF };
/* Result of TOConvAlbhedWord, and the text colours that go with it */
enum { ALBHED_NO_LETTER = 0, ALBHED_CHANGED = 1, ALBHED_KNOWN = 2 };
enum { ALBHED_CLUT_KNOWN = 0x56, ALBHED_CLUT = 0x60 };

/* Distance of two lines. An edge around the characters (FONT_MODE_EDGE, FONT_MODE_ITALIC) takes more space, but _WIDE is not used
 * the same way everywhere: _TODrawMessageWaitNamesp takes it for FONT_MODE_EDGE only, _TODrawMovieMessageWaitNamesp always. */
enum { MESSAGE_LINE_H = 0x14, MESSAGE_LINE_H_WIDE = 0x16 };

/* Scan mode of _TOGetMessageWH: where to stop; the default is the end of the text */
enum {
    MESSAGE_SCAN_TEXT = 0, MESSAGE_SCAN_PAGE = 1, MESSAGE_SCAN_LINE = 3,
    MESSAGE_SCAN_STOP = 0xF, /* the bits that hold one of these */
    MESSAGE_SCAN_NO_ENTRY = 0x100, /* a choice in the text does not set hasInput */
    MESSAGE_SCAN_FLAGS = 0xFF00
};

/* Space behind a character with an edge and behind one with a shadow, and how far the italic font leans */
enum { FONT_EDGE_GAP = 4, FONT_SHADOW_GAP = 2, FONT_ITALIC_LEAN = 5 };

#ifndef g_TOTextItem
extern TextItem g_TOTextItem; /* the character that is drawn next: place, colour, palette */
#endif
#ifndef g_TOGlyphInfo
extern TOGlyphInfo g_TOGlyphInfo;
#endif

static inline void messageItemInit(TextItem *item, int x, int y, int r, int g, int b, int a, int fontMode, int clut)
{
    item->box.x0 = x;
    item->box.y0 = y;
    item->col.c[0] = r;
    item->col.c[1] = g;
    item->col.c[2] = b;
    item->col.c[3] = a;
    item->fontMode = fontMode;
    item->clut = clut;
}

/* MESSAGE_COLOR */
static inline void messageSetColor(TextItem *item, u8 *text)
{
    if ((text[1] & 0xF) != 0) {
        item->clut = (item->clut & 0xF0) | ((text[1] & 0xF) - 1);
    }
    if ((text[1] & 0xF0) >= 0x40) {
        item->clut = (item->clut & 0xF) | ((text[1] & 0xF0) - 0x40);
    }
}

/* A character with a shadow, and one with an edge around it. The next one starts behind it. */
static inline void messageAddChar(TextItem *item, TOGlyphInfo *glyph)
{
    _TOMakePktFont1612Shadow(item, glyph);
    _TOMakePktFont1612Font(item, glyph);
    item->box.x0 += glyph->width + FONT_SHADOW_GAP;
}

static inline void messageAddEdgedChar(TextItem *item, TOGlyphInfo *glyph)
{
    _TOMakePktFont1612Edge(item, glyph);
    _TOMakePktFont1612Font(item, glyph);
    item->box.x0 += glyph->width + FONT_EDGE_GAP;
}

#endif /* FFX_MESSAGE_TEXT_H */
