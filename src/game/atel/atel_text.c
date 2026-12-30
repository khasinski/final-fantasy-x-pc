/* tu_071 0x13a7e0-0x13a940: low; ~TOSetHideSubtitleFlag (config/tu_map.tsv) */
/* Looks up message texts by number in the text tables of the current script controller. Each entry holds the offsets
 * of two strings and an options value; a second table with alternate texts is the one used when the English setting
 * of the save is on. The message natives take the window texts and options from here; without a table the text is a
 * shared empty message. */
#include "common.h"
#include "ffx/atel_expansion.h"
#include "ffx/atel_chr_cmd.h"
#include "ffx/atel_actor_table.h"

enum { ATEL_PRIMARY_STRING = 0, ATEL_SECONDARY_STRING = 1 };
enum { ATEL_MAIN_MESSAGES = 0, ATEL_ALTERNATE_MESSAGES = 1 };

/* Both offsets count bytes from the start of the table. */
char *AtelGetTextEntryString(AtelTextEntry *messages, int index) {
    AtelTextEntry *entry = &messages[index];

    return (char *)messages + entry->offset;
}

char *AtelGetTextEntryAltString(AtelTextEntry *messages, int index) {
    /* A direct field reference folds the low bits into lhu. The game sets them with ori. */
    int byteOffset = index * (int)sizeof(*messages) | (int)offsetof(AtelTextEntry, secondaryOffset);

    return (char *)messages + *(u16 *)((char *)messages + byteOffset);
}

int AtelGetTextEntryOptions(AtelTextEntry *messages, int index) {
    AtelTextEntry *entry = &messages[index];

    return entry->options;
}

#ifdef FFX_TARGET_JP
char *Msg_Get(int index, int secondary) {
    EvGameState *ctrl = AtelGetCurCtrlWork();
    void *text = ctrl->messages;
#else
char *Msg_Get(int index, int secondary, int alternateTable) {
    EvGameState *ctrl = AtelGetCurCtrlWork();
    void *text = alternateTable ? ctrl->alternateMessages : ctrl->messages;
#endif

    if (text != 0) {
        text = secondary ? AtelGetTextEntryAltString(text, index) : AtelGetTextEntryString(text, index);
    } else {
        text = g_AtelEmptyMessage;
    }
    return text;
}

char *Msg_Text(int index) {
#ifdef FFX_TARGET_JP
    return Msg_Get(index, ATEL_PRIMARY_STRING);
#else
    return Msg_Get(index, ATEL_PRIMARY_STRING, ATEL_MAIN_MESSAGES);
#endif
}

char *Msg_TextAlt(int index) {
#ifdef FFX_TARGET_JP
    return Msg_Get(index, ATEL_SECONDARY_STRING);
#else
    return Msg_Get(index, ATEL_SECONDARY_STRING, ATEL_MAIN_MESSAGES);
#endif
}

char *Msg_Text1(int index) {
#ifdef FFX_TARGET_JP
    return Msg_Get(index, ATEL_PRIMARY_STRING);
#else
    return Msg_Get(index, ATEL_PRIMARY_STRING, ATEL_ALTERNATE_MESSAGES);
#endif
}

/* Options always come from the main table, even when the text does not. */
#ifdef FFX_TARGET_JP
int AtelGetMessageOptions(int index) {
#else
int AtelGetMessageOptions(int index, int unused) {
#endif
    EvGameState *ctrl = AtelGetCurCtrlWork();

    return ctrl->messages ? AtelGetTextEntryOptions(ctrl->messages, index) : 0;
}
