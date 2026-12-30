/* libpad: a DualShock 2 in port 1. Its state comes from a script, see "Pads" in docs/PLATFORM.md. */
#include "platform.h"
#include "ffx_features.h"
#ifdef FFX_SDL
#include "sdl_host.h"
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAD_DISCONNECTED = 0, PAD_STABLE = 6, MODE_DUALSHOCK = 7, MODE_DIGITAL = 4, REPLY_BYTES = 32 };

typedef struct Event {
    u32 first, count, every, until;   /* if every is not 0, again after so many until the last beginning */
    u16 buttons;
    u8 stick[4];               /* right x, right y, left x, left y */
} Event;

static const char *const s_Names[16] = {      /* bit 0 first */
    "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE", "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT",
};
static Event *s_Events;
static u32 s_EventCount;
static u16 s_Buttons;
static u8 s_Stick[4] = { 0x80, 0x80, 0x80, 0x80 };
static int s_Open, s_Pressure;

/* Lines "first count word word ...": from vertical blank `first`, for `count` of them, the named buttons are pressed.
 * RX=, RY=, LX= and LY= set a stick to a value from 0 to 255. EVERY=n UNTIL=m repeats the press n vertical blanks after its
 * beginning, and so on, up to and including m. # begins a comment. */
static void readScript(const char *path)
{
    static const char *const sticks[4] = { "RX=", "RY=", "LX=", "LY=" };
    FILE *f = fopen(path, "r");
    char line[512], *word;
    int number = 0, i;

    if (!f) {
        ffxFatal("cannot read the pad script %s", path);
    }
    while (fgets(line, sizeof(line), f)) {
        Event e = { 0, 0, 0, ~0u, 0, { 0x80, 0x80, 0x80, 0x80 } };
        int used = 0;

        number++;
        line[strcspn(line, "#\r\n")] = 0;
        if (line[strspn(line, " \t")] == 0) {
            continue;
        }
        if (sscanf(line, "%u %u%n", &e.first, &e.count, &used) != 2) {
            ffxFatal("%s:%d: expected two numbers", path, number);
        }
        for (word = strtok(line + used, " \t"); word; word = strtok(0, " \t")) {
            for (i = 0; word[i]; i++) {
                word[i] = (char)toupper((u8)word[i]);
            }
            for (i = 0; i < 16 && strcmp(word, s_Names[i]) != 0; i++) {
            }
            if (i < 16) {
                e.buttons |= 1 << i;
                continue;
            }
            if (sscanf(word, "EVERY=%u", &e.every) == 1 || sscanf(word, "UNTIL=%u", &e.until) == 1) {
                continue;
            }
            for (i = 0; i < 4 && strncmp(word, sticks[i], 3) != 0; i++) {
            }
            if (i == 4) {
                ffxFatal("%s:%d: unknown button %s", path, number, word);
            }
            e.stick[i] = (u8)atoi(word + 3);
        }
        s_Events = realloc(s_Events, (s_EventCount + 1) * sizeof(*s_Events));
        if (!s_Events) {
            ffxFatal("out of memory");
        }
        s_Events[s_EventCount++] = e;
    }
    fclose(f);
}

void ffxPadVsync(void)
{
    u32 i;

    s_Buttons = 0;
    memset(s_Stick, 0x80, 4);
    for (i = 0; i < s_EventCount; i++) {
        const Event *e = &s_Events[i];
        u32 age = ffxVsyncCount - e->first;

        if (ffxVsyncCount >= e->first && e->every) {
            u32 times = age / e->every, most = (e->until - e->first) / e->every;

            age -= (times < most ? times : most) * e->every;
        }
        if (ffxVsyncCount >= e->first && age < e->count) {
            s_Buttons |= s_Events[i].buttons;
            memcpy(s_Stick, s_Events[i].stick, 4);
        }
    }
#ifdef FFX_SDL
    sdlPad(&s_Buttons, s_Stick);
#endif
    if (ffxFeatures.cutsceneSkip) {
        /* Hold Start (bit 11) + Select (bit 8) for ~0.5s (25 vsyncs) to toggle cutscene skip.
         * Swallow both buttons while held together so Start does not pause the game,
         * EXCEPT when L1+R1+L2+R2 (bits 0..3) are also held for native PS2 soft reset. */
        enum { SOFT_RESET_SHOULDERS = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) };
        static int comboHeld, comboFired;
        int softReset = ((s_Buttons & SOFT_RESET_SHOULDERS) == SOFT_RESET_SHOULDERS);
        int both = !softReset && ((s_Buttons & ((1 << 8) | (1 << 11))) == ((1 << 8) | (1 << 11)));

        if (both) {
            s_Buttons &= (u16)~((1 << 8) | (1 << 11));
            if (!comboFired && ++comboHeld >= 25) {
                comboFired = 1;
                ffxCutsceneSkipToggle();
            }
        } else {
            comboHeld = comboFired = 0;
        }
    }
}

int scePadInit(int mode)
{
    (void)mode;
    if (ffxOptions.padScript && !s_Events) {
        readScript(ffxOptions.padScript);
    }
    return 1;
}

int scePadEnd(void)
{
    s_Open = 0;
    return 1;
}

int scePadPortOpen(int port, int slot, void *work)
{
    (void)slot, (void)work;
    s_Open |= 1 << port;
    return 1;
}

int scePadPortClose(int port, int slot)
{
    (void)slot;
    s_Open &= ~(1 << port);
    return 1;
}

static int connected(int port)
{
    return port == 0 && (s_Open & 1);
}

int scePadGetState(int port, int slot)
{
    (void)slot;
    return connected(port) ? PAD_STABLE : PAD_DISCONNECTED;
}

/* 0: the last request is complete */
int scePadGetReqState(int port, int slot)
{
    (void)port, (void)slot;
    return 0;
}

int scePadRead(int port, int slot, u8 *data)
{
    static const u8 pressure[12] = { 13, 15, 12, 14, 4, 5, 6, 7, 2, 3, 0, 1 };      /* button bit of each byte */
    int i;

    (void)slot;
    if (!connected(port)) {
        return 0;
    }
    memset(data, 0, REPLY_BYTES);
    data[1] = s_Pressure ? 0x79 : 0x73;
    data[2] = (u8)~(s_Buttons >> 8);      /* 0: pressed. Byte 2 holds SELECT to LEFT */
    data[3] = (u8)~s_Buttons;
    memcpy(data + 4, s_Stick, 4);
    for (i = 0; i < 12 && s_Pressure; i++) {
        data[8 + i] = s_Buttons >> pressure[i] & 1 ? 0xFF : 0;
    }
    return REPLY_BYTES;
}

int scePadInfoMode(int port, int slot, int what, int index)
{
    (void)slot;
    if (!connected(port)) {
        return 0;
    }
    switch (what) {
    case 1:      /* current mode */
    case 2:      /* its extended number */
        return MODE_DUALSHOCK;
    case 3:      /* index of the current mode in the table */
        return 1;
    case 4:      /* the table */
        return index == -1 ? 2 : index == 0 ? MODE_DIGITAL : index == 1 ? MODE_DUALSHOCK : 0;
    }
    return 0;
}

int scePadSetMainMode(int port, int slot, int mode, int lock)
{
    (void)slot, (void)mode, (void)lock;
    return connected(port);
}

int scePadInfoPressMode(int port, int slot)
{
    (void)slot;
    return connected(port);
}

int scePadEnterPressMode(int port, int slot)
{
    (void)slot;
    s_Pressure |= connected(port);
    return connected(port);
}

/* The two motors of a DualShock 2: 0 is the small one, which only turns on and off, 1 the large one with 256 strengths */
enum { MOTORS = 2, ACT_FUNCTION = 1, ACT_KIND = 2, ACT_SIZE = 3, ACT_CURRENT = 4 };
static u8 s_Align[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

int scePadInfoAct(int port, int slot, int actuator, int what)
{
    (void)slot;
    if (!connected(port)) {
        return 0;
    }
    if (actuator == -1) {
        return MOTORS;
    }
    if (actuator < 0 || actuator >= MOTORS) {
        return 0;
    }
    switch (what) {
    case ACT_FUNCTION:
        return 1;
    case ACT_KIND:
        return actuator ? 1 : 2;
    case ACT_SIZE:      /* bytes, 0: one bit */
        return actuator;
    case ACT_CURRENT:
        return actuator ? 20 : 10;
    }
    return 0;
}

/* Both motors may run together: one combination */
int scePadInfoComb(int port, int slot, int list, int index)
{
    (void)slot;
    if (!connected(port)) {
        return 0;
    }
    return list == -1 ? 1 : list != 0 ? 0 : index == -1 ? MOTORS : index;
}

/* data[i] names the motor that byte i of scePadSetActDirect drives */
int scePadSetActAlign(int port, int slot, const void *data)
{
    (void)slot;
    if (connected(port)) {
        memcpy(s_Align, data, sizeof(s_Align));
    }
    return connected(port);
}

int scePadSetActDirect(int port, int slot, const void *data)
{
    const u8 *bytes = data;
    int motors[MOTORS] = { 0, 0 }, i;

    (void)slot;
    if (!connected(port)) {
        return 0;
    }
    for (i = 0; i < (int)sizeof(s_Align); i++) {
        if (s_Align[i] < MOTORS) {
            motors[s_Align[i]] = s_Align[i] ? bytes[i] : (bytes[i] & 1) * 255;
        }
    }
#ifdef FFX_SDL
    sdlRumble(motors[1], motors[0]);
#else
    (void)motors;
#endif
    return 1;
}
