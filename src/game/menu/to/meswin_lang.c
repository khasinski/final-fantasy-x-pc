/* Switches the open message windows to the other language after the English setting was changed in the menu. For each
 * of the eight windows it picks the native or the international text, measures it again and corrects the window
 * position and size. Called by TOMenuOpen when the menu closes. */
#include "common.h"
#include "ffx/menu_queue.h"
#include "ffx/menu_layout.h"
#include "ffx/menu_popup.h"

static inline void set_message_text(TOMsgWindow *message, u8 *start, u8 *page, u8 *end)
{
#ifndef FFX_MSG_LEGACY
    message->messageStart = start;
#else
    (void)start;
#endif
    message->pageStart = page;
    message->text = end;
}

#ifndef FFX_MSG_US
void TOSwapInternationalMessageWindow(void)
{
#ifndef FFX_MSG_EARLY
    int i;
    MessageWindowSet **window = g_TOMessageWindows;

    for (i = 0; i < MESSAGE_WINDOW_COUNT; i++, window++) {
        TOMsgWindow *message = (*window)->message;

        if ((message->state >= MESSAGE_STATE_REVEAL && message->state <= MESSAGE_STATE_END) && message->pageStart != 0) {
            if (MsGetSaveConfigEnglish() == 0) {
                set_message_text((*window)->message, (*window)->message->primaryText, (*window)->message->primaryPage, (*window)->message->primaryEnd);
            } else {
                set_message_text((*window)->message, (*window)->message->alternateText, (*window)->message->alternatePage, (*window)->message->alternateEnd);
            }
            TOSwapRenewMessage((*window)->message);
            TOSetMessageWindowPosition(i, (*window)->align, (*window)->x, (*window)->y);
            TOSnapWindowRect((*window)->window);
            {
                TOMsgWindow *layout = (*window)->message;

                TOSetRectDirect(&layout->box.x0, (s16)(layout->x + (layout->w - layout->textW) / 2), (s16)(layout->y + (layout->h - layout->textH) / 2), layout->textW, layout->textH);
            }
        }
    }
#endif
}
#endif
