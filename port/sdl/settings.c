/* The settings file. */
#include "settings.h"
#include <SDL3/SDL.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const int settingsSpeeds[SPEED_COUNT] = { 100, 150, 200, 300, 400, 800 };

/* in the order of libpad's bits, then the sticks as in sdlPad */
const char *const settingsPadNames[PAD_KEYS] = {
    "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square", "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
    "Right stick left", "Right stick right", "Right stick up", "Right stick down",
    "Left stick left", "Left stick right", "Left stick up", "Left stick down",
};

const Settings settingsDefaults = {
    .resolution = 1,
    .scaling = SCALING_SHARP,
    .software = 2,
    .sharpen = SHARPEN_SUBTLE,
    .aniso = ANISO_8X,
    .volume = VOLUME_STEPS, .musicVolume = VOLUME_STEPS, .voiceVolume = VOLUME_STEPS, .sfxVolume = VOLUME_STEPS, .fmvVolume = VOLUME_STEPS, .turboNormalAudio = 1, .vibration = VIBRATION_STEPS,
    .checkUpdates = 1,
    .keys = {
        SDL_SCANCODE_1, SDL_SCANCODE_3, SDL_SCANCODE_Q, SDL_SCANCODE_E, SDL_SCANCODE_V, SDL_SCANCODE_C, SDL_SCANCODE_X, SDL_SCANCODE_Z,
        SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_RETURN, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT,
        SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT,
        SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_I, SDL_SCANCODE_K, SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_W, SDL_SCANCODE_S,
    },
    .pads = {
        PAD_LEFT_TRIGGER, PAD_RIGHT_TRIGGER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
        SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_DPAD_UP,
        SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    },
    .softResetKey = SDL_SCANCODE_UNKNOWN,
    .softResetPad = PAD_UNBOUND,
};

typedef struct Number {
    const char *name;
    size_t offset;
    int max;
} Number;

#define NUMBER(member, max) { #member, offsetof(Settings, member), max }
static const Number s_Numbers[] = {
    NUMBER(aspect, ASPECT_COUNT - 1), NUMBER(wideHudEdge, 1), NUMBER(resolution, RESOLUTION_COUNT - 1), NUMBER(fullscreen, 1), NUMBER(vsync, VSYNC_COUNT - 1), NUMBER(scaling, SCALING_COUNT - 1), NUMBER(software, 2), NUMBER(showFps, 1),
    NUMBER(sharpen, SHARPEN_COUNT - 1), NUMBER(bloom, BLOOM_COUNT - 1), NUMBER(colorGrade, COLOR_COUNT - 1), NUMBER(crt, CRT_COUNT - 1), NUMBER(aniso, ANISO_COUNT - 1), NUMBER(aa, AA_COUNT - 1), NUMBER(smoothPacing, 1), NUMBER(cameraSmooth, 1), NUMBER(fpsCap, FPS_COUNT - 1), NUMBER(interpolate, 1),
    NUMBER(volume, VOLUME_STEPS), NUMBER(musicVolume, VOLUME_STEPS), NUMBER(voiceVolume, VOLUME_STEPS), NUMBER(sfxVolume, VOLUME_STEPS), NUMBER(fmvVolume, VOLUME_STEPS), NUMBER(mute, 1), NUMBER(muteInBackground, 1), NUMBER(turboNormalAudio, 1), NUMBER(speed, SPEED_COUNT - 1),
    NUMBER(pal60, 1), NUMBER(pauseInBackground, 1), NUMBER(checkUpdates, 1), NUMBER(buttonPrompts, PROMPTS_COUNT - 1), NUMBER(vibration, VIBRATION_STEPS),
    NUMBER(cutsceneSkip, 1), NUMBER(encounters, ENCOUNTERS_COUNT - 1), NUMBER(sharedAp, 1), NUMBER(alwaysSensor, 1),
    NUMBER(autosave, 1), NUMBER(fastSphereGrid, 1), NUMBER(lightningHud, 1),
    NUMBER(capture10x, 1), NUMBER(boostDrops, 1), NUMBER(luluOverdriveFix, 1), NUMBER(forceHighPoly, 1),
    NUMBER(weddingYuna, 1), NUMBER(fieldYuna, 1), NUMBER(autoBattle, 1),
    NUMBER(bugfixes, 1), NUMBER(fixBlastPunch, 1), NUMBER(fixDeltaAttack, 1), NUMBER(fixOpuVran, 1),
    NUMBER(fixMoviePack, 1), NUMBER(fixUnderwaterSfx, 1), NUMBER(fixMiscBugs, 1),
    NUMBER(fixWidescreenChr, 1), NUMBER(fixFpuClamp, 1), NUMBER(fixAuronPonytail, 1), NUMBER(fixHiddenWeapon, 1), NUMBER(fixSeymourWedding, 1), NUMBER(fixKimahriPoint, 1), NUMBER(fixKimahriHair, 1),
    NUMBER(dbgEngineDebug, 1), NUMBER(dbgEffectDebug, 1), NUMBER(dbgMenuDebugHud, 1),
    NUMBER(dbgBlitzCheats, 1), NUMBER(dbgInvincible, 1), NUMBER(dbgFreeMp, 1), NUMBER(dbgAlwaysCrit, 1),
    NUMBER(dbgFixedDamage, FIXED_DAMAGE_COUNT - 1), NUMBER(dbgApGil100x, 1), NUMBER(dbgRareSteal, 1), NUMBER(dbgFirstStrike, 1),
};
enum { NUMBERS = sizeof(s_Numbers) / sizeof(*s_Numbers) };

static int validKey(int key)
{
    return key > SDL_SCANCODE_UNKNOWN && key < SDL_SCANCODE_COUNT && key != SDL_SCANCODE_ESCAPE;
}

static int validPad(int button)
{
    return (button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT) || button == PAD_LEFT_TRIGGER || button == PAD_RIGHT_TRIGGER;
}

static void set(Settings *s, const char *name, const char *text)
{
    char *end;
    long value = strtol(text, &end, 10);
    int i;

    if (!strcmp(name, "disc")) {
        if (strlen(text) < sizeof(s->disc)) {
            strcpy(s->disc, text);
        }
        return;
    }
    if (!strcmp(name, "lastUpdateCheck")) {
        char *end64;
        long long ts = strtoll(text, &end64, 10);
        if (end64 != text && !*end64 && ts >= 0) {
            s->lastUpdateCheck = (int64_t)ts;
        }
        return;
    }
    if (!strcmp(name, "lastUpdateTag")) {
        if (strlen(text) < sizeof(s->lastUpdateTag)) {
            strcpy(s->lastUpdateTag, text);
        }
        return;
    }
    if (end == text || *end) {
        return;
    }
    for (i = 0; i < NUMBERS; i++) {
        if (!strcmp(name, s_Numbers[i].name) && value >= 0 && value <= s_Numbers[i].max) {
            *(int *)((char *)s + s_Numbers[i].offset) = (int)value;
        }
    }
    if (!strcmp(name, "key Soft reset") && (value == SDL_SCANCODE_UNKNOWN || validKey((int)value))) {
        s->softResetKey = (int)value;
        return;
    }
    if (!strcmp(name, "pad Soft reset") && (value == PAD_UNBOUND || validPad((int)value))) {
        s->softResetPad = (int)value;
        return;
    }
    for (i = 0; i < PAD_KEYS; i++) {
        if (!strncmp(name, "key ", 4) && !strcmp(name + 4, settingsPadNames[i]) && validKey((int)value)) {
            s->keys[i] = (int)value;
        }
        if (i < PAD_BUTTONS && !strncmp(name, "pad ", 4) && !strcmp(name + 4, settingsPadNames[i]) && validPad((int)value)) {
            s->pads[i] = (int)value;
        }
    }
}

int settingsLoad(Settings *s, const char *path)
{
    char line[SETTINGS_PATH + 64], *equals, *end;
    SDL_IOStream *f = SDL_IOFromFile(path, "rb");
    size_t size;
    char *text, *at, *next;

    if (!f) {
        return -1;
    }
    text = SDL_LoadFile_IO(f, &size, true);
    for (at = text; at && *at; at = next) {
        size_t n = strcspn(at, "\r\n");

        next = at + n + strspn(at + n, "\r\n");
        if (n >= sizeof(line)) {
            continue;
        }
        memcpy(line, at, n);
        line[n] = 0;
        equals = strstr(line, " = ");
        if (*line != '#' && equals) {
            *equals = 0;
            end = equals + 3;
            set(s, line, end);
        }
    }
    SDL_free(text);
    return 0;
}

int settingsSave(const Settings *s, const char *path)
{
    char temporary[SETTINGS_PATH + 8];
    SDL_IOStream *f;
    int i, ok;

    if ((size_t)snprintf(temporary, sizeof(temporary), "%s.new", path) >= sizeof(temporary)) {
        return -1;
    }
    f = SDL_IOFromFile(temporary, "wb");
    if (!f) {
        return -1;
    }
    ok = SDL_IOprintf(f, "# Final Fantasy X, written by the Escape menu\n") > 0;
    for (i = 0; i < NUMBERS; i++) {
        ok &= SDL_IOprintf(f, "%s = %d\n", s_Numbers[i].name, *(const int *)((const char *)s + s_Numbers[i].offset)) > 0;
    }
    ok &= SDL_IOprintf(f, "disc = %s\n", s->disc) > 0;
    for (i = 0; i < PAD_KEYS; i++) {
        ok &= SDL_IOprintf(f, "key %s = %d\n", settingsPadNames[i], s->keys[i]) > 0;
    }
    for (i = 0; i < PAD_BUTTONS; i++) {
        ok &= SDL_IOprintf(f, "pad %s = %d\n", settingsPadNames[i], s->pads[i]) > 0;
    }
    ok &= SDL_IOprintf(f, "key Soft reset = %d\n", s->softResetKey) > 0;
    ok &= SDL_IOprintf(f, "pad Soft reset = %d\n", s->softResetPad) > 0;
    ok &= SDL_IOprintf(f, "lastUpdateCheck = %lld\n", (long long)s->lastUpdateCheck) > 0;
    ok &= SDL_IOprintf(f, "lastUpdateTag = %s\n", s->lastUpdateTag) > 0;
    ok &= SDL_CloseIO(f);
    if (!ok || !SDL_RenamePath(temporary, path)) {
        SDL_RemovePath(temporary);
        return -1;
    }
    return 0;
}
