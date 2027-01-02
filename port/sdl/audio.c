/* The game makes 960 stereo frames per vertical blank. The device has its own clock. Slowly adjust the wait in window.c
 * to keep about five vertical blanks queued before the next write, without changing the pitch or the emulated time.
 * When running faster than 100% (or during fast-forward), a Hann-windowed overlap-add (OLA) time-scaler compresses time
 * while preserving the original pitch (no chipmunk distortion at 2x-8x speed). */
#include "sdl.h"
#include "ffx_features.h"
#include <math.h>
#include <string.h>

enum { RATE = 48000, FRAME = 4, MAX_STOCK = 5 * RATE / 50 * FRAME, TOO_MUCH = RATE / 2 * FRAME, MOST_SPEED = 8 };
enum { OLA_WIN = 960, OLA_HOP = 480, OLA_CAP = 16384 };

typedef struct Samples {
    const s16 *data;
    u32 count;
} Samples;

static SDL_AudioStream *s_Stream;
static int s_Adjust, s_Min = TOO_MUCH, s_Max;
static unsigned s_Writes, s_Empty, s_Dropped;
static Uint64 s_TurboLastNs, s_TurboFracNs;

int sdlTurboNormalAudio(void)
{
    int on = ffxOptions.window && !ffxOptions.wave && !ffxCutsceneSkipActive &&
             sdlSettings.turboNormalAudio && (sdlFastForward() || sdlSpeed() > 100);
    if (!on) {
        s_TurboLastNs = 0;
        s_TurboFracNs = 0;
    }
    return on;
}

u32 sdlTurboAudioSamplesDue(u32 maxPerVsync)
{
    Uint64 now = SDL_GetTicksNS();
    Uint64 dt, num, samples;
    u32 cap = maxPerVsync * 2u;

    if (!s_TurboLastNs || now <= s_TurboLastNs) {
        s_TurboLastNs = now;
        return 0;
    }
    dt = now - s_TurboLastNs;
    s_TurboLastNs = now;
    if (dt > 100000000ULL) { /* clamp >100 ms stalls */
        dt = 100000000ULL;
    }
    num = dt * (Uint64)RATE + s_TurboFracNs;
    samples = num / 1000000000ULL;
    s_TurboFracNs = num % 1000000000ULL;
    if (samples > cap) {
        samples = cap;
    }
    return (u32)samples;
}

/* Pitch-independent OLA time-scaler state (active only when speed > 100% or fast-forwarding) */
static float s_Hann[OLA_WIN];
static int s_HannReady;
static s16 s_OlaIn[OLA_CAP * 2];
static u32 s_OlaCount, s_OlaSkip;
static float s_OlaAccum[OLA_HOP * 2];
static int s_OlaActive;

static void olaInit(void)
{
    int i;

    if (s_HannReady) {
        return;
    }
    for (i = 0; i < OLA_WIN; i++) {
        s_Hann[i] = 0.5f * (1.0f - cosf(2.0f * 3.14159265358979323846f * (float)i / (float)OLA_WIN));
    }
    s_HannReady = 1;
}

static void olaReset(void)
{
    s_OlaCount = s_OlaSkip = 0;
    memset(s_OlaAccum, 0, sizeof(s_OlaAccum));
    s_OlaActive = 0;
}

static s16 olaClamp(float x)
{
    if (x > 32767.0f) {
        return 32767;
    }
    if (x < -32768.0f) {
        return -32768;
    }
    return (s16)(x >= 0.0f ? x + 0.5f : x - 0.5f);
}

/* Time-compress stereo PCM by factor `rate` (1.0..8.0) without altering pitch. Returns output frames written to `out`. */
static u32 olaProcess(const s16 *in, u32 inFrames, float rate, s16 *out, u32 maxOutFrames)
{
    u32 outFrames = 0, step, i;

    olaInit();
    if (rate < 1.0f) {
        rate = 1.0f;
    } else if (rate > (float)MOST_SPEED) {
        rate = (float)MOST_SPEED;
    }
    /* A fast analysis hop can extend beyond this field's input. */
    if (s_OlaSkip) {
        u32 skip = inFrames < s_OlaSkip ? inFrames : s_OlaSkip;

        s_OlaSkip -= skip;
        if (skip == inFrames) {
            return 0;
        }
        in += skip * 2;
        inFrames -= skip;
    }
    if (inFrames > OLA_CAP - s_OlaCount) {
        /* Keep newest audio if caller pushes a huge burst */
        u32 keep = OLA_CAP / 2;
        if (s_OlaCount > keep) {
            memmove(s_OlaIn, s_OlaIn + (s_OlaCount - keep) * 2, keep * 2 * sizeof(s16));
            s_OlaCount = keep;
        }
        if (inFrames > OLA_CAP - s_OlaCount) {
            in += (inFrames - (OLA_CAP - s_OlaCount)) * 2;
            inFrames = OLA_CAP - s_OlaCount;
        }
    }
    memcpy(s_OlaIn + s_OlaCount * 2, in, inFrames * 2 * sizeof(s16));
    s_OlaCount += inFrames;
    step = (u32)((float)OLA_HOP * rate + 0.5f);
    if (step < OLA_HOP) {
        step = OLA_HOP;
    }
    while (s_OlaCount >= OLA_WIN && outFrames + OLA_HOP <= maxOutFrames) {
        for (i = 0; i < OLA_HOP; i++) {
            float w0 = s_Hann[i];
            float w1 = s_Hann[OLA_HOP + i];

            out[(outFrames + i) * 2 + 0] = olaClamp(s_OlaAccum[i * 2 + 0] + (float)s_OlaIn[i * 2 + 0] * w0);
            out[(outFrames + i) * 2 + 1] = olaClamp(s_OlaAccum[i * 2 + 1] + (float)s_OlaIn[i * 2 + 1] * w0);
            s_OlaAccum[i * 2 + 0] = (float)s_OlaIn[(OLA_HOP + i) * 2 + 0] * w1;
            s_OlaAccum[i * 2 + 1] = (float)s_OlaIn[(OLA_HOP + i) * 2 + 1] * w1;
        }
        outFrames += OLA_HOP;
        if (step >= s_OlaCount) {
            s_OlaSkip = step - s_OlaCount;
            s_OlaCount = 0;
        } else {
            memmove(s_OlaIn, s_OlaIn + step * 2, (s_OlaCount - step) * 2 * sizeof(s16));
            s_OlaCount -= step;
        }
    }
    s_OlaActive = 1;
    return outFrames;
}

int sdlSoundAdjust(void)
{
    return s_Adjust;
}

void sdlSoundReport(void)
{
    if (s_Writes) {
        ffxLog("audio: %u writes, %u underruns, %u drops, queued before write %d..%d frames",
               s_Writes, s_Empty, s_Dropped, s_Min / FRAME, s_Max / FRAME);
    }
}

/* Keep playback frequency ratio at 1.0 so fast-forward never shifts pitch. */
void sdlSoundApply(void)
{
    int silent = sdlSettings.mute || (sdlSettings.muteInBackground && !(SDL_GetWindowFlags(sdlWindow()) & SDL_WINDOW_INPUT_FOCUS));

    ffxSoundSetMixVolumes(sdlSettings.musicVolume * 100 / VOLUME_STEPS,
                          sdlSettings.voiceVolume * 100 / VOLUME_STEPS,
                          sdlSettings.sfxVolume * 100 / VOLUME_STEPS,
                          sdlSettings.fmvVolume * 100 / VOLUME_STEPS);
    if (s_Stream) {
        SDL_SetAudioStreamGain(s_Stream, silent ? 0 : (float)sdlSettings.volume / VOLUME_STEPS);
        SDL_SetAudioStreamFrequencyRatio(s_Stream, 1.0f);
    }
}

void sdlSoundPause(int pause)
{
    if (s_Stream && s_Writes) {
        (pause ? SDL_PauseAudioStreamDevice : SDL_ResumeAudioStreamDevice)(s_Stream);
    }
}

static void soundOnMain(void *arg)
{
    static const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, RATE };
    static const u8 silence[MAX_STOCK];
    static s16 stretched[OLA_CAP * 2];
    static int failed, stalled;
    const Samples *samples = arg;
    SDL_AudioStream *stream = s_Stream;
    int speed = sdlSpeed(), fast = sdlFastForward();
    int framesPerField = ffxFeatures.pal60 ? (RATE / 60) : (int)ffxRegion->audioFramesPerVsync;
    int fieldBytes = framesPerField * FRAME;
    int stock = 5 * fieldBytes, most = TOO_MUCH;
    const s16 *outData = samples->data;
    u32 outCount = samples->count;
    int waiting, correction;

    if (failed) {
        return;
    }
    if (!stream) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, 0, 0);
        }
        if (!stream) {
            goto error;
        }
        ffxLog("audio: %s, %d Hz stereo", SDL_GetCurrentAudioDriver(), RATE);
        s_Stream = stream;
        sdlSoundApply();
    }
    waiting = SDL_GetAudioStreamQueued(stream);
    /* A delayed device callback can push a whole block over the limit. Give the
     * device up to two fields to drain it, once per stall. Do not spend the
     * following fields catching up with this wait. */
    if (waiting > most && !stalled && !fast) {
        Uint64 start = SDL_GetTicks();

        do {
            SDL_Delay(1);
            waiting = SDL_GetAudioStreamQueued(stream);
        } while (waiting > most && SDL_GetTicks() - start < 40);
        stalled = waiting > most;
        sdlRestartClock();
    }
    if (waiting < 0) {
        goto error;
    }
    if ((speed > 100 || fast) && !sdlTurboNormalAudio()) {
        float rate = fast ? (waiting > stock ? (float)MOST_SPEED : 4.0f) : (float)speed / 100.0f;

        outCount = olaProcess(samples->data, samples->count, rate, stretched, OLA_CAP);
        outData = stretched;
        if (!outCount) {
            return;
        }
    } else if (s_OlaActive) {
        olaReset();
    }
    if (waiting > most) {      /* fast forward or a device that has stopped */
        s_Dropped++;
        return;
    }
    stalled = 0;
    if (!waiting) {
        int padBytes = s_Writes ? fieldBytes : stock;
        if (padBytes > MAX_STOCK) {
            padBytes = MAX_STOCK;
        }
        if (s_Writes) {
            s_Empty++;
            ffxLog("audio: output queue ran empty");
        }
        if (!SDL_PutAudioStreamData(stream, silence, padBytes)) {
            goto error;
        }
        /* Opening the device can take many fields. Do not try to catch up with the time spent there. */
        sdlRestartClock();
        waiting = padBytes;
    }
    if (!SDL_PutAudioStreamData(stream, outData, (int)(outCount * FRAME)) ||
        (!s_Writes && !SDL_ResumeAudioStreamDevice(stream))) {
        goto error;
    }
    s_Writes++;
    if (ffxOptions.traceSound && ffxVsyncCount >= ffxOptions.traceSound && (s_Writes % 250 == 0 || waiting > s_Max)) {
        ffxLog("audio: %d frames queued before write", waiting / FRAME);
    }
    s_Min = waiting < s_Min ? waiting : s_Min;
    s_Max = waiting > s_Max ? waiting : s_Max;

    /* Gentle dynamic rate control (±0.8%, inaudible) so PipeWire/PulseAudio/ALSA
     * and non-50Hz displays stay smoothly locked without underruns or hard drops. */
    if (speed == 100 && !fast) {
        float err = (float)(waiting - stock) / (float)(stock > 0 ? stock : 1);
        float ratio = 1.0f + err * 0.004f;
        if (ratio < 0.992f) {
            ratio = 0.992f;
        } else if (ratio > 1.008f) {
            ratio = 1.008f;
        }
        SDL_SetAudioStreamFrequencyRatio(stream, ratio);
    } else {
        SDL_SetAudioStreamFrequencyRatio(stream, 1.0f);
    }

    /* Normally stay within 1% of the field rate. A slow device (including a virtual audio
     * driver) can fall behind by more than that. Above 140 ms, drain the excess over
     * 8 fields before the 200 ms limit starts discarding whole blocks. */
    correction = (int)((s64)(waiting - stock) * 1000000000 / (64 * RATE * FRAME));
    correction = correction < -200000 ? -200000 : correction > 200000 ? 200000 : correction;
    if (waiting > stock + 2 * fieldBytes) {
        int excess = waiting - stock - 2 * fieldBytes;

        correction += (int)((s64)excess * 1000000000 / (8 * RATE * FRAME));
    }
    s_Adjust += (correction - s_Adjust) / 8;
    return;

error:
    ffxLog("no sound output: %s", SDL_GetError());
    if (stream) {
        SDL_DestroyAudioStream(stream);
        s_Stream = 0;
    }
    s_Adjust = 0;
    failed = 1;
}

void sdlSound(const s16 *data, u32 count)
{
    Samples samples = { data, count };

    if (count) {
        sdlCall(soundOnMain, &samples);
    }
}
