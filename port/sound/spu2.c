/* The SPU2: two cores with 24 voices each, reverberation, and input of sample data by DMA. One call makes one sample (48 kHz).
 * Addresses are in halfwords, as in the registers. Core 0 is an input of core 1, and core 1 is what is heard.
 *
 * DMA and ADPCM reads touch a whole transfer or block at once. Interrupts are delivered on the next IOP step. */
#include "iop.h"
#include "checksum.h"
#include <stdio.h>
#include <string.h>
extern char *getenv(const char *);

enum { WORDS = 0x100000, VOICES = 24 };
enum { ATTACK, DECAY, SUSTAIN, RELEASE, OFF };
enum { R_PMON = 0x180, R_NON = 0x184, R_VMIXL = 0x188, R_VMIXEL = 0x18C, R_VMIXR = 0x190, R_VMIXER = 0x194, R_MMIX = 0x198, R_ATTR = 0x19A, R_IRQA = 0x19C,
       R_KON = 0x1A0, R_KOFF = 0x1A4, R_TSA = 0x1A8, R_DATA = 0x1AC, R_ADMAS = 0x1B0, R_ADDRESSES = 0x1C0, R_ESA = 0x2E0, R_REVERB = 0x2E4,
       R_EEA = 0x33C, R_ENDX = 0x340, R_STATX = 0x344, R_VOLUMES = 0x760, R_IRQINFO = 0x7C2 };
enum { VOLL, VOLR, PITCH, ADSR1, ADSR2, ENVX, VOLXL, VOLXR };
enum { MVOLL, MVOLR, EVOLL, EVOLR, AVOLL, AVOLR, BVOLL, BVOLR, MVOLXL, MVOLXR, IIR, COMB1, COMB2, COMB3, COMB4, WALL, APF1, APF2, IN_L, IN_R };
enum { D_APF1, D_APF2, M_LSAME, M_RSAME, M_LCOMB1, M_RCOMB1, M_LCOMB2, M_RCOMB2, D_LSAME, D_RSAME, M_LDIFF, M_RDIFF, M_LCOMB3, M_RCOMB3,
       M_LCOMB4, M_RCOMB4, D_LDIFF, D_RDIFF, M_LAPF1, M_RAPF1, M_LAPF2, M_RAPF2 };
enum { DMA_READY = 0x80, DMA_BUSY = 0x400, SECOND_HALF = 0x200 };

typedef struct Ramp {                  /* a value between 0 and 0x7FFF that moves by a rate */
    s32 value;
    s32 wait;
} Ramp;

typedef struct Voice {
    u32 ssa;                           /* start address at KON (in halfwords) */
    u32 next;                          /* the block that is decoded next */
    u32 loop;
    int loopFixed;                     /* the program set it: marks in the sample do not move it */
    int loopSet;                       /* the program set it since the last start */
    int phase;
    Ramp envelope, volume[2];
    u32 at;                            /* 4096ths of a sample */
    s16 samples[28], last[4];          /* a block, and what the interpolation needs, the newest at the end */
    int index;                         /* the next in samples */
    int flags;
    s32 old1, old2;                    /* of the decoder */
    s32 out;
} Voice;

typedef struct Core {
    Voice voices[VOICES];
    Ramp master[2];
    u32 address;                       /* of a transfer, in halfwords */
    u32 dmaFrom, dmaLeft, dmaDelay;    /* bytes; samples until the transfer is reported */
    int dmaRunning, dmaDirect;         /* direct: straight to the output, 1024 bytes in 256 samples (ADMA) */
    s32 noise, noiseTimer;
    u32 reverbAt;
    s32 down[2][64], up[2][64];        /* the filters between 48 and 24 kHz */
    s32 reverbOut[2];
} Core;

static s16 s_Memory[WORDS];
static u16 s_Registers[0x800 / 2];
static Core s_Cores[2];
static u32 s_Position;                 /* in the areas of sound memory that show the last 512 samples */
static int s_Quality = SPU_QUALITY_EXACT;
static volatile int s_WantSpeech;
static volatile int s_SpeechLoudest;
static u32 s_SpeechMask[2];
static volatile int s_MixMusic = 100, s_MixVoice = 100, s_MixSfx = 100, s_MixFmv = 100;
static volatile int s_MixActive;

static int clampPct(int v)
{
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

void ffxSoundSetMixVolumes(int music, int voice, int sfx, int fmv)
{
    s_MixMusic = clampPct(music);
    s_MixVoice = clampPct(voice);
    s_MixSfx = clampPct(sfx);
    s_MixFmv = clampPct(fmv);
    s_MixActive = (s_MixMusic != 100 || s_MixVoice != 100 || s_MixSfx != 100 || s_MixFmv != 100);
}

int spuMixMusic(void) { return s_MixMusic; }
int spuMixVoice(void) { return s_MixVoice; }
int spuMixSfx(void) { return s_MixSfx; }
int spuMixFmv(void) { return s_MixFmv; }

void ffxSoundWantSpeechLevel(int on)
{
    s_WantSpeech = on ? 1 : 0;
    if (!on) {
        s_SpeechLoudest = 0;
    }
}

int ffxSoundGetSpeechLevel(void)
{
    int peak = s_SpeechLoudest;
    s_SpeechLoudest = 0;
    return peak > 32767 ? 32767 : peak;
}

void spuRecordSpeechPeak(s32 l, s32 r)
{
    if (!s_WantSpeech) {
        return;
    }
    if (l < 0) {
        l = -l;
    }
    if (r < 0) {
        r = -r;
    }
    if (l > s_SpeechLoudest) {
        s_SpeechLoudest = l;
    }
    if (r > s_SpeechLoudest) {
        s_SpeechLoudest = r;
    }
}

static void refreshSpeechMask(int core)
{
    static const u32 kStreams[2] = { 0x2880u, 0x10000u };
    enum { kStreamWords = 0x1000u };
    u32 voices = 0, piece = 0;
    int i;

    for (i = 0; i < VOICES; i++) {
        const Voice *v = &s_Cores[core].voices[i];
        if (v->phase == OFF || v->ssa - kStreams[core] >= kStreamWords) {
            continue;
        }
        if (voices && v->ssa != piece) {
            s_SpeechMask[core] = 0;
            return;
        }
        voices |= 1u << i;
        piece = v->ssa;
    }
    s_SpeechMask[core] = voices;
}

void spuSetQuality(int quality)
{
    s_Quality = quality ? SPU_QUALITY_HQ : SPU_QUALITY_EXACT;
}

int spuGetQuality(void)
{
    return s_Quality;
}
/* Four phases of a symmetric filter. Generated from a Blackman-windowed sinc and checked against all 512
 * coefficients in https://psx-spx.consoledev.net/soundprocessingunitspu/#spu-pitch. See docs/SOUND.md. */
static const s16 s_Filter[512] = {
       -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,
        0,     0,     0,     0,     0,     0,     0,     1,     1,     1,     1,     2,     2,     2,     3,     3,
        3,     4,     4,     5,     5,     6,     7,     7,     8,     9,     9,    10,    11,    12,    13,    14,
       15,    16,    17,    18,    19,    21,    22,    24,    25,    27,    28,    30,    32,    33,    35,    37,
       39,    41,    44,    46,    48,    51,    53,    56,    58,    61,    64,    67,    70,    73,    77,    80,
       84,    87,    91,    95,    99,   103,   107,   111,   116,   120,   125,   130,   135,   140,   145,   150,
      156,   161,   167,   173,   179,   186,   192,   199,   205,   212,   219,   227,   234,   242,   250,   257,
      266,   274,   283,   291,   300,   309,   319,   328,   338,   348,   358,   369,   379,   390,   401,   412,
      424,   436,   448,   460,   473,   485,   498,   512,   525,   539,   553,   567,   582,   597,   612,   627,
      643,   659,   675,   692,   708,   726,   743,   761,   779,   797,   816,   835,   854,   874,   894,   914,
      935,   956,   977,   999,  1020,  1043,  1066,  1089,  1112,  1136,  1160,  1184,  1209,  1234,  1260,  1286,
     1312,  1339,  1366,  1394,  1422,  1450,  1479,  1508,  1537,  1567,  1598,  1628,  1660,  1691,  1723,  1756,
     1789,  1822,  1856,  1890,  1924,  1959,  1995,  2031,  2067,  2104,  2141,  2179,  2217,  2256,  2295,  2334,
     2374,  2415,  2456,  2497,  2539,  2582,  2624,  2668,  2712,  2756,  2801,  2846,  2892,  2938,  2985,  3032,
     3079,  3128,  3176,  3225,  3275,  3325,  3376,  3427,  3479,  3531,  3584,  3637,  3691,  3745,  3799,  3855,
     3910,  3967,  4023,  4081,  4138,  4197,  4255,  4315,  4374,  4435,  4495,  4557,  4619,  4681,  4744,  4807,
     4871,  4935,  5000,  5065,  5131,  5197,  5264,  5332,  5399,  5468,  5536,  5606,  5676,  5746,  5817,  5888,
     5959,  6032,  6104,  6177,  6251,  6325,  6400,  6475,  6550,  6626,  6702,  6779,  6856,  6934,  7012,  7091,
     7170,  7249,  7329,  7409,  7490,  7571,  7653,  7735,  7817,  7900,  7983,  8066,  8150,  8234,  8319,  8404,
     8489,  8575,  8661,  8748,  8834,  8922,  9009,  9097,  9185,  9273,  9362,  9451,  9541,  9630,  9720,  9811,
     9901,  9992, 10083, 10174, 10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577, 13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001, 18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399, 21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927, 22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

#define CORE(core, offset) s_Registers[((core) * 0x400 + (offset)) / 2]
#define VOLUME(core, i) s_Registers[(R_VOLUMES + (core) * 0x28) / 2 + (i)]

static s32 clamp16(s32 x)
{
    return x < -0x8000 ? -0x8000 : x > 0x7FFF ? 0x7FFF : x;
}

/* Soft-clip 32-bit float sample into 16-bit range: linear up to +/-30000, smooth knee above. */
static s16 softClamp16(float x)
{
    const float knee = 30000.0f;
    const float headroom = 2767.0f;

    if (x > knee) {
        float over = x - knee;
        x = knee + headroom * (over / (over + headroom));
    } else if (x < -knee) {
        float over = -x - knee;
        x = -knee - headroom * (over / (over + headroom));
    }
    if (x > 32767.0f) {
        return 32767;
    }
    if (x < -32768.0f) {
        return -32768;
    }
    return (s16)(x >= 0.0f ? x + 0.5f : x - 0.5f);
}

static u32 pair(int core, u32 offset)      /* an address: upper half first */
{
    return ((u32)CORE(core, offset) << 16 | CORE(core, offset + 2)) & (WORDS - 1);
}

/* Both cores watch the shared memory. The IRQ stays latched until the driver clears bit 6 of ATTR. */
static inline void accessRam(u32 first, u32 words)
{
    int core;

    if (!((CORE(0, R_ATTR) | CORE(1, R_ATTR)) & 0x40)) {
        return;
    }
    for (core = 0; core < 2; core++) {
        u16 bit = (u16)(4 << core);

        if ((CORE(core, R_ATTR) & 0x40) && !(CORE(0, R_IRQINFO) & bit) &&
            ((pair(core, R_IRQA) - first) & (WORDS - 1)) < words) {
            CORE(0, R_IRQINFO) |= bit;
            iopInterrupt(IRQ_SPU);
        }
    }
}

static inline s16 *soundWord(u32 address)
{
    accessRam(address, 1);
    return &s_Memory[address];
}

static u32 mask(int core, u32 offset)      /* one bit for each voice: lower half first */
{
    return CORE(core, offset) | (u32)CORE(core, offset + 2) << 16;
}

/* ---- envelopes ---- */

static int wait(Ramp *r, u32 rate, int slower)
{
    int shift = (int)(rate >> 2) - 11;

    if (r->wait > 0) {
        r->wait--;
        return 0;
    }
    r->wait = ((shift > 0 ? 1 << shift : 1) << (slower ? 2 : 0)) - 1;
    return 1;
}

/* rate: 0 (fast) to 127 (never) */
static void rampUp(Ramp *r, u32 rate, int exponential)
{
    int shift = 11 - (int)(rate >> 2);

    if (rate < 127 && wait(r, rate, exponential && r->value > 0x6000)) {
        r->value += (7 - (s32)(rate & 3)) << (shift > 0 ? shift : 0);
        r->value = r->value > 0x7FFF ? 0x7FFF : r->value;
    }
}

static void rampDown(Ramp *r, u32 rate, int exponential)
{
    int shift = 11 - (int)(rate >> 2);

    if (rate < 127 && wait(r, rate, 0)) {
        s32 step = (-8 + (s32)(rate & 3)) * (1 << (shift > 0 ? shift : 0));

        r->value += exponential ? step * r->value >> 15 : step;
        r->value = r->value < 0 ? 0 : r->value;
    }
}

static s32 volume(Ramp *r, u16 set)
{
    if (!(set & 0x8000)) {
        r->wait = 0;
        r->value = (s16)(set << 1);
        return r->value;
    }
    if (r->value < 0) {
        r->value = -r->value > 0x7FFF ? 0x7FFF : -r->value;
    }
    if (set & 0x2000) {
        rampDown(r, set & 127, set >> 14 & 1);
    } else {
        rampUp(r, set & 127, set >> 14 & 1);
    }
    return set & 0x1000 ? -r->value : r->value;
}

static void envelope(Voice *v, u32 adsr1, u32 adsr2)
{
    Ramp *r = &v->envelope;

    switch (v->phase) {
    case ATTACK:
        rampUp(r, adsr1 >> 8 & 127, adsr1 >> 15);
        if (r->value >= 0x7FFF) {
            v->phase = DECAY;
            r->wait = 0;
        }
        break;
    case DECAY:
        rampDown(r, (adsr1 >> 4 & 15) << 2, 1);
        if (r->value <= (s32)((adsr1 & 15) + 1) << 11) {
            v->phase = SUSTAIN;
            r->wait = 0;
        }
        break;
    case SUSTAIN:
        if (adsr2 >> 14 & 1) {
            rampDown(r, adsr2 >> 6 & 127, adsr2 >> 15);
        } else {
            rampUp(r, adsr2 >> 6 & 127, adsr2 >> 15);
        }
        break;
    case RELEASE:
        if ((adsr2 & 31) < 31) {
            rampDown(r, (adsr2 & 31) << 2, adsr2 >> 5 & 1);
        }
        if (r->value <= 0) {
            v->phase = OFF;
            refreshSpeechMask(v >= s_Cores[1].voices ? 1 : 0);
        }
        break;
    }
}

/* ---- voices ---- */

/* 16 bytes: filter and shift, flags (1 last, 2 repeat, 4 the loop begins here), 28 differences of 4 bits */
static void decodeBlock(Voice *v)
{
    static const s32 filters[8][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
    const u8 *block = (const u8 *)(s_Memory + (v->next & (WORDS - 8)));
    int shift = block[0] & 15, i;
    const s32 *f = filters[block[0] >> 4 & 7];

    accessRam(v->next, 8);
    v->flags = block[1];
    if (v->flags & 4 && !v->loopFixed) {
        v->loop = v->next;
    }
    shift = shift > 12 ? 9 : shift;
    for (i = 0; i < 28; i++) {
        s32 nibble = block[2 + i / 2] >> (i & 1) * 4 & 15;
        s32 x = (s32)(s16)(nibble << 12) >> shift;

        x = clamp16(x + ((v->old1 * f[0] + v->old2 * f[1] + 32) >> 6));
        v->old2 = v->old1;
        v->old1 = x;
        v->samples[i] = (s16)x;
    }
    v->index = 0;
}

static void start(int core, int i)
{
    Voice *v = &s_Cores[core].voices[i];

    v->next = pair(core, R_ADDRESSES + (u32)i * 12) & ~7u;
    v->ssa = v->next;
    /* The game's samples carry no loop marks. Its driver writes the loop address just before the start, so keep it. */
    if (!v->loopSet) {
        v->loop = v->next;
    }
    v->loopFixed = v->loopSet;
    v->loopSet = 0;
    v->phase = ATTACK;
    refreshSpeechMask(core);
    v->envelope.value = v->envelope.wait = 0;
    v->at = 0;
    v->old1 = v->old2 = 0;
    v->flags = 0;
    memset(v->last, 0, sizeof(v->last));
    decodeBlock(v);
    CORE(core, R_ENDX + (i >> 4) * 2) &= (u16)~(1 << (i & 15));
    {
        static int traceSpu = -1;
        if (traceSpu < 0) {
            traceSpu = getenv("FFX_TRACE_SPU") != NULL;
        }
        if (traceSpu && core == 1) {
            const u16 *r = &CORE(core, i * 16);
            u32 lsa = pair(core, R_ADDRESSES + (u32)i * 12 + 4);
            u32 vmixel = mask(core, R_VMIXEL);
            fprintf(stderr, "[SPU KON] c=%d v=%2d ssa=%05X lsa=%05X pitch=%04X vol=%04X/%04X adsr=%04X:%04X rvon=%d evol=%04X/%04X\n",
                    core, i, v->next, lsa, r[PITCH], r[VOLL], r[VOLR], r[ADSR1], r[ADSR2],
                    (int)((vmixel >> i) & 1), VOLUME(core, EVOLL), VOLUME(core, EVOLR));
        }
    }
}

static void advance(int core, int i)       /* by one sample of the voice */
{
    Voice *v = &s_Cores[core].voices[i];

    memmove(v->last, v->last + 1, 3 * sizeof(s16));
    v->last[3] = v->samples[v->index++];
    if (v->index < 28) {
        return;
    }
    if (v->flags & 1) {
        CORE(core, R_ENDX + (i >> 4) * 2) |= (u16)(1 << (i & 15));
        v->next = v->loop;
        if (!(v->flags & 2)) {
            v->phase = OFF;
            v->envelope.value = 0;
            refreshSpeechMask(core);
        }
    } else {
        v->next = (v->next + 8) & (WORDS - 1);
    }
    decodeBlock(v);
}

static s32 voice(int core, int i, s32 modulator, int modulated, int noisy)
{
    Voice *v = &s_Cores[core].voices[i];
    const u16 *r = &CORE(core, i * 16);
    u32 fraction = v->at >> 4 & 255;
    s32 pitch = r[PITCH], x;

    if (v->phase == OFF) {
        return v->out = 0;
    }
    x = noisy ? s_Cores[core].noise
              : (v->last[0] * s_Filter[255 - fraction] >> 15) + (v->last[1] * s_Filter[511 - fraction] >> 15) +
                (v->last[2] * s_Filter[256 + fraction] >> 15) + (v->last[3] * s_Filter[fraction] >> 15);
    x = clamp16(x) * v->envelope.value >> 15;
    if (modulated) {
        pitch = (s16)pitch * (modulator + 0x8000) >> 15 & 0xFFFF;
    }
    v->at += (u32)(pitch > 0x3FFF ? 0x3FFF : pitch);
    for (; v->at >= 0x1000; v->at -= 0x1000) {
        advance(core, i);
        if (v->phase == OFF) {
            break;
        }
    }
    envelope(v, r[ADSR1], r[ADSR2]);
    return v->out = x;
}

static float voiceFloat(int core, int i, s32 modulator, int modulated, int noisy)
{
    Voice *v = &s_Cores[core].voices[i];
    const u16 *r = &CORE(core, i * 16);
    s32 pitch = r[PITCH];
    float sample;

    if (v->phase == OFF) {
        v->out = 0;
        return 0.0f;
    }
    if (noisy) {
        sample = (float)s_Cores[core].noise;
    } else {
        /* 4-tap Catmull-Rom cubic Hermite interpolation with full 12-bit fractional phase */
        float t = (float)(v->at & 0xFFF) * (1.0f / 4096.0f);
        float y0 = (float)v->last[0];
        float y1 = (float)v->last[1];
        float y2 = (float)v->last[2];
        float y3 = (float)v->last[3];
        float c0 = y1;
        float c1 = 0.5f * (y2 - y0);
        float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);

        sample = ((c3 * t + c2) * t + c1) * t + c0;
    }
    sample *= (float)v->envelope.value * (1.0f / 32768.0f);
    if (modulated) {
        pitch = (s16)pitch * (modulator + 0x8000) >> 15 & 0xFFFF;
    }
    v->at += (u32)(pitch > 0x3FFF ? 0x3FFF : pitch);
    for (; v->at >= 0x1000; v->at -= 0x1000) {
        advance(core, i);
        if (v->phase == OFF) {
            break;
        }
    }
    envelope(v, r[ADSR1], r[ADSR2]);
    v->out = clamp16((s32)sample);
    return sample;
}

static void noise(Core *c, u32 rate)
{
    c->noiseTimer -= (s32)(rate & 3) + 4;
    if (c->noiseTimer < 0) {
        u32 level = (u32)c->noise, bit = ~(level >> 15 ^ level >> 12 ^ level >> 11 ^ level >> 10) & 1;

        c->noise = (s16)(level << 1 | bit);
        do {
            c->noiseTimer += 0x20000 >> (rate >> 2);
        } while (c->noiseTimer < 0 && rate >> 2 < 15);
        c->noiseTimer = c->noiseTimer < 0 ? 0 : c->noiseTimer;
    }
}

/* ---- reverberation: 24 kHz ---- */

static s16 *reverbWord(int core, u32 begin, u32 size, s32 offset)
{
    s32 at = (s32)((s_Cores[core].reverbAt + (u32)offset) % size);

    return soundWord((begin + (u32)(at < 0 ? at + (s32)size : at)) & (WORDS - 1));
}

static void reverbStep(int core, const s32 in[2], s32 out[2])
{
    u32 begin = pair(core, R_ESA), end = ((u32)CORE(core, R_EEA) << 16 | 0xFFFF) & (WORDS - 1), size = end - begin + 1;
    int writes = CORE(core, R_ATTR) >> 7 & 1, side;
#define COEF(i) ((s32)(s16)VOLUME(core, i))
#define AT(i) ((s32)pair(core, R_REVERB + (u32)(i) * 4))
#define WORD(offset) (*reverbWord(core, begin, size, (s32)size + (offset) % (s32)size))
#define PUT(offset, value) do { if (writes) { WORD(offset) = (s16)clamp16(value); } } while (0)

    out[0] = out[1] = 0;
    if (begin >= end) {
        return;
    }
    s_Cores[core].reverbAt %= size;
    /* Stage 1: Same-side and cross-side IIR reflections across both L & R before comb taps.
     * Clamp the IIR input (x + wall), NOT the difference (iirIn - old), matching real PS2 SPU2. */
    for (side = 0; side < 2; side++) {
        s32 x = in[side] * COEF(IN_L + side) >> 15;
        s32 same = AT(M_LSAME + side), different = AT(M_LDIFF + side);
        s32 iir = COEF(IIR), invIir = 0x8000 - iir;
        s32 old, iirIn;

        old = WORD(same - 1);
        iirIn = clamp16(x + (WORD(AT(D_LSAME + side)) * COEF(WALL) >> 15));
        PUT(same, (s32)(((s64)iirIn * iir + (s64)old * invIir) >> 15));

        old = WORD(different - 1);
        iirIn = clamp16(x + (WORD(AT(D_LDIFF + !side)) * COEF(WALL) >> 15));
        PUT(different, (s32)(((s64)iirIn * iir + (s64)old * invIir) >> 15));
    }
    /* Stage 2: Comb filter accumulation (clamped to 16-bit) and cascaded APF1 / APF2 */
    for (side = 0; side < 2; side++) {
        s32 old, sum;

        sum = clamp16((WORD(AT(M_LCOMB1 + side)) * COEF(COMB1) >> 15) + (WORD(AT(M_LCOMB2 + side)) * COEF(COMB2) >> 15) +
                      (WORD(AT(M_LCOMB3 + side)) * COEF(COMB3) >> 15) + (WORD(AT(M_LCOMB4 + side)) * COEF(COMB4) >> 15));
        old = WORD(AT(M_LAPF1 + side) - AT(D_APF1));
        sum = clamp16(sum - (old * COEF(APF1) >> 15));
        PUT(AT(M_LAPF1 + side), sum);
        sum = clamp16((sum * COEF(APF1) >> 15) + old);
        old = WORD(AT(M_LAPF2 + side) - AT(D_APF2));
        sum = clamp16(sum - (old * COEF(APF2) >> 15));
        PUT(AT(M_LAPF2 + side), sum);
        out[side] = clamp16((sum * COEF(APF2) >> 15) + old);
    }
    s_Cores[core].reverbAt++;
#undef COEF
#undef AT
#undef WORD
#undef PUT
}

/* A low-pass with 39 taps at half the rate */
static s32 halfBand(const s32 *line, u32 newest, int shift)
{
    static const s32 taps[10] = { -1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246 };
    s64 sum = (s64)line[(newest - 19) & 63] * 0x4000;
    u32 i;

    for (i = 0; i < 10; i++) {
        sum += (s64)taps[i] * (line[(newest - i * 2) & 63] + line[(newest - 38 + i * 2) & 63]);
    }
    return (s32)(sum >> shift);
}

static void reverb(int core, const s32 in[2], s32 out[2])
{
    Core *c = &s_Cores[core];
    int side;

    /* Fast skip when reverb output volume is 0 and reverb RAM writes are disabled */
    if (!VOLUME(core, EVOLL) && !VOLUME(core, EVOLR) && !(CORE(core, R_ATTR) & 0x80)) {
        out[0] = out[1] = 0;
        return;
    }
    for (side = 0; side < 2; side++) {
        c->down[side][s_Position & 63] = in[side];
        c->up[side][s_Position & 63] = 0;
    }
    if (s_Position & 1) {
        s32 x[2] = { clamp16(halfBand(c->down[0], s_Position, 15)), clamp16(halfBand(c->down[1], s_Position, 15)) }, y[2];

        reverbStep(core, x, y);
        c->up[0][s_Position & 63] = y[0];
        c->up[1][s_Position & 63] = y[1];
    }
    for (side = 0; side < 2; side++) {
        out[side] = clamp16(halfBand(c->up[side], s_Position, 14));
    }
}

/* ---- DMA ---- */

void spuDmaStart(int core, u32 address, u32 bytes, int fromMemory)
{
    Core *c = &s_Cores[core];
    u32 i;

    c->dmaFrom = address & (IOP_RAM - 1);
    c->dmaLeft = bytes;
    c->dmaRunning = 1;
    c->dmaDirect = fromMemory && (CORE(core, R_ADMAS) & (1 << core));
    CORE(core, R_STATX) = (u16)((CORE(core, R_STATX) & ~DMA_READY) | DMA_BUSY);
    if (c->dmaDirect) {
        return;
    }
    accessRam(c->address, bytes / 2);
    for (i = 0; i + 1 < bytes; i += 2, c->address = (c->address + 1) & (WORDS - 1)) {
        u8 *memory = iopRam + ((c->dmaFrom + i) & (IOP_RAM - 1));

        if (fromMemory) {
            memcpy(&s_Memory[c->address], memory, 2);
        } else {
            memcpy(memory, &s_Memory[c->address], 2);
        }
    }
    c->dmaFrom += bytes;
    c->dmaLeft = 0;
    c->dmaDelay = bytes / 256 + 1;
}

void spuDmaStop(int core)
{
    s_Cores[core].dmaRunning = 0;
    s_Cores[core].dmaLeft = 0;
}

u32 spuDmaAddress(int core)
{
    return s_Cores[core].dmaFrom;
}

int spuDmaBusy(int core)
{
    return s_Cores[core].dmaRunning;
}

static void dmaDone(int core)
{
    s_Cores[core].dmaRunning = 0;
    CORE(core, R_STATX) = (u16)((CORE(core, R_STATX) & ~DMA_BUSY) | DMA_READY);
    iopInterrupt(core ? IRQ_DMA7 : IRQ_DMA4);
}

static void dma(int core)
{
    Core *c = &s_Cores[core];

    if ((s_Position & 255) == 0) {      /* one half of the input was played: it gets the next 256 samples */
        u32 half = ~s_Position & 256, side;
        int direct = c->dmaRunning && c->dmaDirect;

        for (side = 0; side < 2; side++) {
            u32 n = direct ? c->dmaLeft < 512 ? c->dmaLeft : 512 : 0;

            u32 address = core * 0x400 + 0x2000 + side * 0x200 + half;

            accessRam(address, 256);
            memset(s_Memory + address, 0, 512);
            if (n && c->dmaFrom + n <= IOP_RAM) {
                memcpy(s_Memory + address, iopRam + c->dmaFrom, n);
            }
            c->dmaFrom += n;
            c->dmaLeft -= n;
        }
        if (direct && !c->dmaLeft) {
            dmaDone(core);
        }
    }
    if (c->dmaRunning && !c->dmaDirect && --c->dmaDelay == 0) {
        dmaDone(core);
    }
}

/* ---- registers ---- */

static void keys(int core, u32 first, u16 bits, int on)
{
    u32 i;

    for (i = first; bits && i < VOICES; i++, bits >>= 1) {
        if (!(bits & 1)) {
            continue;
        }
        if (on) {
            start(core, (int)i);
        } else if (s_Cores[core].voices[i].phase < RELEASE) {
            s_Cores[core].voices[i].phase = RELEASE;
            s_Cores[core].voices[i].envelope.wait = 0;
        }
    }
}

u16 spuRead(u32 offset)
{
    int core = offset >> 10 & 1;
    u32 r = offset & 0x3FE;

    offset &= 0x7FE;
    if (offset < 0x760 && r < 0x180) {
        const Voice *v = &s_Cores[core].voices[r >> 4];

        switch (r >> 1 & 7) {
        case ENVX:
            return (u16)v->envelope.value;
        case VOLXL:
        case VOLXR:
            return (u16)v->volume[(r >> 1 & 7) - VOLXL].value;
        }
    } else if (offset < 0x760 && r >= R_ADDRESSES && r < R_ESA) {
        const Voice *v = &s_Cores[core].voices[(r - R_ADDRESSES) / 12];
        u32 word = (r - R_ADDRESSES) % 12 / 2, address;

        if (word >= 2) {
            address = word >= 4 ? (v->next + 1 + (u32)v->index / 4) & (WORDS - 1) : v->loop;
            return (u16)(word & 1 ? address : address >> 16);
        }
    } else if (offset < 0x760 && r == R_DATA) {
        u16 value = (u16)*soundWord(s_Cores[core].address);

        s_Cores[core].address = (s_Cores[core].address + 1) & (WORDS - 1);
        return value;
    } else if (offset == R_VOLUMES + MVOLXL * 2 || offset == R_VOLUMES + MVOLXR * 2) {
        return (u16)s_Cores[0].master[offset / 2 & 1].value;
    } else if (offset == R_VOLUMES + 0x28 + MVOLXL * 2 || offset == R_VOLUMES + 0x28 + MVOLXR * 2) {
        return (u16)s_Cores[1].master[offset / 2 & 1].value;
    }
    return s_Registers[offset / 2];
}

void spuWrite(u32 offset, u16 value)
{
    int core = offset >> 10 & 1;
    u32 r = offset & 0x3FE;

    offset &= 0x7FE;
    if (offset == R_IRQINFO) {
        return;
    }
    if (offset >= 0x760 || r == R_STATX) {
        if (r != R_STATX || offset >= 0x760) {
            s_Registers[offset / 2] = value;
        }
        return;
    }
    if (r >= R_ENDX && r < R_STATX) {      /* any value forgets the ends */
        s_Registers[offset / 2] = 0;
        return;
    }
    s_Registers[offset / 2] = value;
    if (r >= R_ADDRESSES && r < R_ESA && (r - R_ADDRESSES) % 12 / 2 >= 2) {
        Voice *v = &s_Cores[core].voices[(r - R_ADDRESSES) / 12];
        u32 word = (r - R_ADDRESSES) % 12 / 2;

        if (word < 4) {
            v->loop = (word & 1 ? (v->loop & 0xF0000) | value : (v->loop & 0xFFFF) | (u32)value << 16) & (WORDS - 1) & ~7u;
            v->loopFixed = v->loopSet = 1;
        }
    } else if (r == R_KON || r == R_KON + 2) {
        keys(core, (r - R_KON) * 8, value, 1);
    } else if (r == R_KOFF || r == R_KOFF + 2) {
        keys(core, (r - R_KOFF) * 8, value, 0);
    } else if (r == R_ATTR) {
        if (!(value & 0x40)) {
            CORE(0, R_IRQINFO) &= (u16)~(4 << core);
        }
        if (!(value & 0x30)) {      /* no kind of transfer is chosen */
            CORE(core, R_STATX) &= (u16)~(DMA_READY | DMA_BUSY);
        }
    } else if (r == R_TSA || r == R_TSA + 2) {
        s_Cores[core].address = pair(core, R_TSA);
    } else if (r == R_DATA) {
        *soundWord(s_Cores[core].address) = (s16)value;
        s_Cores[core].address = (s_Cores[core].address + 1) & (WORDS - 1);
    } else if (r >= R_ESA && r < R_REVERB) {
        s_Cores[core].reverbAt = 0;
    }
}

/* ---- a sample ---- */

static void mix(int core, const s32 outside[2], s32 out[2])
{
    Core *c = &s_Cores[core];
    u32 on[4] = { mask(core, R_VMIXL), mask(core, R_VMIXR), mask(core, R_VMIXEL), mask(core, R_VMIXER) };
    u32 modulated = mask(core, R_PMON), noisy = mask(core, R_NON), select = CORE(core, R_MMIX), area = core ? 0xC00 : 0x400;
    int mixActive = s_MixActive;
    u32 says = (s_WantSpeech || (mixActive && s_MixVoice != (core ? s_MixSfx : s_MixMusic))) ? s_SpeechMask[core] : 0;
    s32 sums[4] = { 0 }, wet[2], in[2], result[2];      /* dry left, dry right, wet left, wet right */
    int i, side;

    dma(core);
    noise(c, CORE(core, R_ATTR) >> 8 & 63);
    for (i = 0; i < VOICES; i++) {
        s32 x = voice(core, i, i ? c->voices[i - 1].out : 0, i && (modulated >> i & 1), noisy >> i & 1);
        int isSpeech = (int)((says >> i) & 1u);
        int pct = mixActive ? (isSpeech ? s_MixVoice : (core ? s_MixSfx : s_MixMusic)) : 100;

        for (side = 0; side < 2; side++) {
            s32 y = x * volume(&c->voices[i].volume[side], CORE(core, i * 16 + side * 2)) >> 15;

            if (isSpeech && (on[side] >> i & 1)) {
                s32 ay = y < 0 ? -y : y;
                if (ay > s_SpeechLoudest) {
                    s_SpeechLoudest = ay;
                }
            }
            if (pct != 100) {
                y = (y * pct) / 100;
            }
            sums[side] += on[side] >> i & 1 ? y : 0;
            sums[2 + side] += on[2 + side] >> i & 1 ? y : 0;
        }
        if (i == 1 || i == 3) {
            *soundWord(area + (i == 3 ? 0x200 : 0) + s_Position) = (s16)x;
        }
    }
    for (i = 0; i < 4; i++) {
        sums[i] = clamp16(sums[i]);
        *soundWord((core ? 0x1800 : 0x1000) + i * 0x200 + (int)s_Position) = (s16)sums[i];
    }
    for (side = 0; side < 2; side++) {
        s32 direct = *soundWord(0x2000 + core * 0x400 + side * 0x200 + s_Position) * (s16)VOLUME(core, BVOLL + side) >> 15;
        s32 other = outside[side] * (s16)VOLUME(core, AVOLL + side) >> 15;
        if (mixActive && s_MixFmv != 100) {
            direct = (direct * s_MixFmv) / 100;
        }

        result[side] = (select >> (11 - side) & 1 ? sums[side] : 0) + (select >> (7 - side) & 1 ? direct : 0) +
                       (select >> (3 - side) & 1 ? other : 0);
        in[side] = clamp16((select >> (9 - side) & 1 ? sums[2 + side] : 0) + (select >> (5 - side) & 1 ? direct : 0) +
                           (select >> (1 - side) & 1 ? other : 0));
    }
    reverb(core, in, wet);
    for (side = 0; side < 2; side++) {
        s32 x = clamp16(result[side] + (wet[side] * (s16)VOLUME(core, EVOLL + side) >> 15));

        out[side] = x * volume(&c->master[side], VOLUME(core, MVOLL + side)) >> 15;
    }
}

static void mixFloat(int core, const float outside[2], float out[2])
{
    Core *c = &s_Cores[core];
    u32 on[4] = { mask(core, R_VMIXL), mask(core, R_VMIXR), mask(core, R_VMIXEL), mask(core, R_VMIXER) };
    u32 modulated = mask(core, R_PMON), noisy = mask(core, R_NON), select = CORE(core, R_MMIX), area = core ? 0xC00 : 0x400;
    int mixActive = s_MixActive;
    u32 says = (s_WantSpeech || (mixActive && s_MixVoice != (core ? s_MixSfx : s_MixMusic))) ? s_SpeechMask[core] : 0;
    float sums[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, result[2];
    s32 in[2], wet[2];
    int i, side;

    dma(core);
    noise(c, CORE(core, R_ATTR) >> 8 & 63);
    for (i = 0; i < VOICES; i++) {
        if (c->voices[i].phase == OFF && !(noisy >> i & 1)) {
            c->voices[i].out = 0;
            if (i == 1 || i == 3) {
                *soundWord(area + (i == 3 ? 0x200 : 0) + s_Position) = 0;
            }
            continue;
        }
        float x = voiceFloat(core, i, i ? c->voices[i - 1].out : 0, i && (modulated >> i & 1), noisy >> i & 1);
        int isSpeech = (int)((says >> i) & 1u);
        float gain = mixActive ? ((float)(isSpeech ? s_MixVoice : (core ? s_MixSfx : s_MixMusic)) * 0.01f) : 1.0f;

        for (side = 0; side < 2; side++) {
            float y = x * ((float)volume(&c->voices[i].volume[side], CORE(core, i * 16 + side * 2)) * (1.0f / 32768.0f));

            if (on[side] >> i & 1) {
                if (isSpeech) {
                    s32 ay = (s32)(y < 0.0f ? -y : y);
                    if (ay > s_SpeechLoudest) {
                        s_SpeechLoudest = ay;
                    }
                }
                sums[side] += mixActive ? (y * gain) : y;
            }
            if (on[2 + side] >> i & 1) {
                sums[2 + side] += mixActive ? (y * gain) : y;
            }
        }
        if (i == 1 || i == 3) {
            *soundWord(area + (i == 3 ? 0x200 : 0) + s_Position) = (s16)clamp16((s32)x);
        }
    }
    for (i = 0; i < 4; i++) {
        *soundWord((core ? 0x1800 : 0x1000) + i * 0x200 + (int)s_Position) = (s16)clamp16((s32)sums[i]);
    }
    for (side = 0; side < 2; side++) {
        float direct = (float)(*soundWord(0x2000 + core * 0x400 + side * 0x200 + s_Position)) *
                       ((float)(s16)VOLUME(core, BVOLL + side) * (1.0f / 32768.0f));
        float other = outside[side] * ((float)(s16)VOLUME(core, AVOLL + side) * (1.0f / 32768.0f));
        float wetIn;
        if (mixActive && s_MixFmv != 100) {
            direct *= (float)s_MixFmv * 0.01f;
        }

        result[side] = (select >> (11 - side) & 1 ? sums[side] : 0.0f) + (select >> (7 - side) & 1 ? direct : 0.0f) +
                       (select >> (3 - side) & 1 ? other : 0.0f);
        wetIn = (select >> (9 - side) & 1 ? sums[2 + side] : 0.0f) + (select >> (5 - side) & 1 ? direct : 0.0f) +
                (select >> (1 - side) & 1 ? other : 0.0f);
        in[side] = softClamp16(wetIn);
    }
    reverb(core, in, wet);
    for (side = 0; side < 2; side++) {
        float x = result[side] + (float)wet[side] * ((float)(s16)VOLUME(core, EVOLL + side) * (1.0f / 32768.0f));

        out[side] = x * ((float)volume(&c->master[side], VOLUME(core, MVOLL + side)) * (1.0f / 32768.0f));
    }
}

void spuSample(s16 out[2])
{
    int side;

    if (s_Quality == SPU_QUALITY_HQ) {
        static const float nothing[2] = { 0.0f, 0.0f };
        float first[2], second[2];

        mixFloat(0, nothing, first);
        for (side = 0; side < 2; side++) {
            *soundWord(0x800 + side * 0x200 + (int)s_Position) = softClamp16(first[side]);
        }
        mixFloat(1, first, second);
        out[0] = softClamp16(second[0]);
        out[1] = softClamp16(second[1]);
    } else {
        static const s32 nothing[2];
        s32 first[2], second[2];

        mix(0, nothing, first);
        for (side = 0; side < 2; side++) {
            *soundWord(0x800 + side * 0x200 + (int)s_Position) = (s16)first[side];
        }
        mix(1, first, second);
        out[0] = (s16)clamp16(second[0]);
        out[1] = (s16)clamp16(second[1]);
    }
    s_Position = (s_Position + 1) & 511;
    for (side = 0; side < 2; side++) {
        CORE(side, R_STATX) = (u16)((CORE(side, R_STATX) & ~SECOND_HALF) | (s_Position & 256 && CORE(side, R_ATTR) >> 15 ? SECOND_HALF : 0));
    }
}

u32 spuMemoryChecksum(void)
{
    return ffxChecksum(s_Memory, sizeof(s_Memory));
}

u32 spuRegisterChecksum(void)
{
    return ffxChecksum(s_Registers, sizeof(s_Registers));
}

void spuReset(void)
{
    int i, k;

    s_Position = 0;
    s_SpeechMask[0] = s_SpeechMask[1] = 0;
    memset(s_Memory, 0, sizeof(s_Memory));
    memset(s_Registers, 0, sizeof(s_Registers));
    memset(s_Cores, 0, sizeof(s_Cores));
    for (i = 0; i < 2; i++) {
        s_Cores[i].noise = 1;
        for (k = 0; k < VOICES; k++) {
            s_Cores[i].voices[k].phase = OFF;
        }
    }
}
