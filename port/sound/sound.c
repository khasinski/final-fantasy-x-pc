/* The sound system: the game's driver on the IO processor (iop.c) and the sound chip (spu2.c). It makes 960 samples per
 * vertical blank on PAL (50 Hz) and 800 on NTSC (60 Hz), so sound and game stay in lockstep regardless of host speed. */
#include "iop.h"
#include "sound.h"
#include "ffx_features.h"
#include "ffx/host_hooks.h"
#include "backend.h"
#include "../platform/platform.h"
#ifdef FFX_SDL
#include "sdl_host.h"
#endif
#include <stdio.h>
#include <string.h>

enum { MAX_PER_VSYNC = SPU_RATE / 50, PER_VSYNC_NTSC = SPU_RATE / 60 }; /* 960 PAL (50 Hz), 800 NTSC (60 Hz) */
static s16 s_Samples[MAX_PER_VSYNC * 2 * 8];
static u32 s_Count;                        /* in s_Samples */
static s64 s_Ahead;                        /* samples that calls took before their vertical blank */
static FILE *s_Wave;
static u32 s_WaveBytes;
static int s_State;                        /* 0: not started, 1: runs, -1: not possible */
static int s_UseNative;                    /* 0: IOP interpreter (iop.c), 1: native C driver (native.c) */

static void put(u8 *p, u32 value, int bytes)
{
    for (; bytes--; value >>= 8) {
        *p++ = (u8)value;
    }
}

static void waveHeader(void)
{
    u8 h[44] = "RIFF....WAVEfmt ";

    put(h + 4, 36 + s_WaveBytes, 4);
    put(h + 16, 16, 4);
    put(h + 20, 1, 2);
    put(h + 22, 2, 2);
    put(h + 24, SPU_RATE, 4);
    put(h + 28, SPU_RATE * 4, 4);
    put(h + 32, 4, 2);
    put(h + 34, 16, 2);
    memcpy(h + 36, "data", 4);
    put(h + 40, s_WaveBytes, 4);
    fseek(s_Wave, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), s_Wave);
    fseek(s_Wave, 0, SEEK_END);
}

static void flush(void)
{
    if (s_Wave && s_Count) {
        s_WaveBytes += (u32)fwrite(s_Samples, 1, s_Count * 4, s_Wave);
    }
#ifdef FFX_SDL
    if (ffxOptions.window) {
        sdlSound(s_Samples, s_Count);
    }
#endif
    s_Count = 0;
}

static void sample(void)
{
    if (s_UseNative) {
        nativeStep(s_Samples + s_Count * 2);
    } else {
        iopStep();
        spuSample(s_Samples + s_Count * 2);
    }
    s_Ahead++;
    if (++s_Count == sizeof(s_Samples) / 4) {
        flush();
    }
}

static int running(void)
{
    if (!s_State) {
        s_State = (s_UseNative ? nativeBoot() : iopBoot()) == 0 ? 1 : -1;
        ffxLog(s_State > 0 ? "sound: the driver runs" : "sound: none");
        if (s_State > 0 && ffxOptions.wave) {
            s_Wave = fopen(ffxOptions.wave, "wb");
            if (!s_Wave) {
                ffxFatal("cannot write %s", ffxOptions.wave);
            }
            waveHeader();
        }
    }
    return s_State > 0;
}

static void call(u32 server, int command, const void *send, int sendSize, void *receive, int receiveSize)
{
    memset(receive, 0, (size_t)receiveSize);
    if (running() && (s_UseNative ? nativeCall(server, command, send, sendSize, receive, receiveSize)
                                  : iopCall(server, command, send, sendSize, receive, receiveSize)) != 0) {
        ffxLog("sound: no server 0x%X", server);
    }
}

static u32 samplesPerVsync(void)
{
    return ffxFeatures.pal60 ? (u32)PER_VSYNC_NTSC : ffxRegion->audioFramesPerVsync;
}

static int done(u32 server, int wait)
{
    u32 i, limit = samplesPerVsync();

    for (i = 0; !(s_UseNative ? nativeDone(server) : iopDone(server)); i++) {
        if (!wait || i == limit) {
            return 0;
        }
        sample();
    }
    return 1;
}

static void transfer(u32 address, const void *data, int size)
{
    if (!running()) {
        return;
    }
    if (size < 0 || address >= IOP_RAM || (u32)size > IOP_RAM - address) {
        ffxFatal("sound: %d bytes for 0x%X on the IO processor", size, address);
    }
    ffxCopyHeapBytes(iopRam + address, data, (unsigned)size);
}

static void vsync(unsigned int count)
{
    (void)count;
    if (s_State > 0) {
#ifdef FFX_SDL
        if (sdlTurboNormalAudio()) {
            u32 due = sdlTurboAudioSamplesDue(samplesPerVsync());
            u32 i;

            for (i = 0; i < due; i++) {
                sample();
            }
            s_Ahead = 0;
            if (s_Count >= samplesPerVsync() / 2) {
                flush();
            }
            return;
        }
#endif
        for (s_Ahead -= (s64)samplesPerVsync(); s_Ahead < 0;) {
            sample();
        }
        flush();
    }
}

static const FfxSound s_Sound = { call, done, transfer, vsync };

void ffxSoundSetHq(int hq)
{
    spuSetQuality(hq ? SPU_QUALITY_HQ : SPU_QUALITY_EXACT);
}

int ffxSoundSelect(const char *name)
{
    if (!strcmp(name, "iop")) {
        s_UseNative = 0;
        ffxSound = &s_Sound;
        return 0;
    }
    if (!strcmp(name, "native")) {
        s_UseNative = 1;
        ffxSound = &s_Sound;
        return 0;
    }
    return strcmp(name, "null") ? -1 : 0;
}

void ffxSoundReport(void)
{
    if (s_State > 0) {
        flush();
        if (s_UseNative) {
            nativeReport();
        } else {
            iopReport();
        }
#ifdef FFX_SDL
        sdlSoundReport();
#endif
    }
    if (s_Wave) {
        waveHeader();
        fclose(s_Wave);
        s_Wave = 0;
    }
}
