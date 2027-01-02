/* Native C sound driver backend (--sound native).
 * Implements the Final Fantasy X SQS/IOPSOUND RPC protocol (servers 0x1000 and 0x1001),
 * wave bank SPU2 RAM management, AKAO/SQS BGM & SE sequencing, VS/VAG voice & battle
 * streaming, shout streaming, and movie straight-PCM streaming directly in C against
 * spu2.c, ffxDiscRead, and mods.h — without the R3000A MIPS interpreter (iop.c). */
#include "iop.h"
#include "mods.h"
#include "../platform/platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Fixed IOP RAM transfer windows returned to EE in SqsInitIop (RPC 1) */
enum {
    BUF_MUSIC_ADDR     = 0x020000, /* 0x10000 bytes: BGM / SEB / SEP transfer buffer */
    BUF_WAVE_INFO_ADDR = 0x030000, /* 0x05000 bytes: wave sector offset table (5120 u32s) */
    BUF_MUSIC_INFO_ADDR= 0x038000, /* 0x00800 bytes: music sector offset table (512 u32s) */
    BUF_WAVE_ADDR      = 0x040000, /* 0x31000 bytes: battle wave / straight stream / battle voice */
    BUF_SHOUT_ADDR     = 0x080000, /* 0xA0000 bytes: shout ADPCM buffer */

    SPU_MEM_START      = 0x005010, /* first free SPU2 byte address (after work/capture areas) */
    SPU_MEM_END        = 0x1DC000, /* end of usable SPU2 wave RAM (leave reverb area at top) */

    MAX_WAVE_BANKS     = 128,
    MAX_BGM_SLOTS      = 2,
    MAX_BGM_TRACKS     = 32,
    MAX_SE_TRACKS      = 24,
    MAX_SEP_SLOTS      = 512,
    MAX_HW_VOICES      = 48,
    SEQ_TICK_SAMPLES   = SPU_RATE / 240 /* 200 samples per 240 Hz sequencer tick */
};

/* ---- SPU2 register helpers ---- */

enum {
    R_PMON = 0x180, R_VMIXL = 0x188, R_VMIXEL = 0x18C, R_VMIXR = 0x190, R_VMIXER = 0x194,
    R_MMIX = 0x198, R_ATTR = 0x19A, R_KON = 0x1A0, R_KOFF = 0x1A4, R_TSA = 0x1A8, R_DATA = 0x1AC,
    R_ADDRESSES = 0x1C0, R_ESA = 0x2E0, R_REVERB = 0x2E4, R_EEA = 0x33C, R_VOLUMES = 0x760
};

static u32 rd32(const u8 *p)
{
    u32 v;

    memcpy(&v, p, 4);
    return v;
}

static u16 rd16(const u8 *p)
{
    u16 v;

    memcpy(&v, p, 2);
    return v;
}

static s32 clamp16(s32 x)
{
    return x < -32768 ? -32768 : x > 32767 ? 32767 : x;
}

static void spuWriteCore(int core, u32 offset, u16 value)
{
    spuWrite((u32)core * 0x400 + offset, value);
}

static void spuSetVoiceReg(int core, int v, int reg, u16 val)
{
    spuWriteCore(core, (u32)v * 16 + (u32)reg * 2, val);
}

static void spuSetVoiceLoop(int core, int v, u32 lsaByte)
{
    u32 base = R_ADDRESSES + (u32)v * 12;
    u32 lsa = (lsaByte >> 1) & 0xFFFFFu;

    spuWriteCore(core, base + 4, (u16)(lsa >> 16));
    spuWriteCore(core, base + 6, (u16)(lsa & 0xFFFF));
}

static void spuSetVoiceAddr(int core, int v, u32 ssaByte, u32 lsaByte)
{
    u32 base = R_ADDRESSES + (u32)v * 12;
    u32 ssa = (ssaByte >> 1) & 0xFFFFFu;

    spuWriteCore(core, base + 0, (u16)(ssa >> 16));
    spuWriteCore(core, base + 2, (u16)(ssa & 0xFFFF));
    spuSetVoiceLoop(core, v, lsaByte);
}

static void spuKeyOn(int core, u32 mask)
{
    if (mask & 0xFFFFu) {
        spuWriteCore(core, R_KON, (u16)(mask & 0xFFFFu));
    }
    if (mask >> 16) {
        spuWriteCore(core, R_KON + 2, (u16)(mask >> 16));
    }
}

static void spuKeyOff(int core, u32 mask)
{
    if (mask & 0xFFFFu) {
        spuWriteCore(core, R_KOFF, (u16)(mask & 0xFFFFu));
    }
    if (mask >> 16) {
        spuWriteCore(core, R_KOFF + 2, (u16)(mask >> 16));
    }
}

static void spuUpload(u32 spuByteAddr, const u8 *data, u32 bytes)
{
    u32 halfAddr = (spuByteAddr >> 1) & 0xFFFFFu;
    u32 i;

    spuWriteCore(0, R_TSA, (u16)(halfAddr >> 16));
    spuWriteCore(0, R_TSA + 2, (u16)(halfAddr & 0xFFFF));
    for (i = 0; i + 1 < bytes; i += 2) {
        spuWriteCore(0, R_DATA, rd16(data + i));
    }
}

static u32 s_RevMask[2];
static int s_RevEnabled = 1;
static u16 s_RevDepth[2] = { 0x2800, 0x3200 };

static void spuSetVoiceReverb(int core, int v, int on)
{
    if (on) {
        s_RevMask[core] |= (1u << v);
    } else {
        s_RevMask[core] &= ~(1u << v);
    }
    spuWriteCore(core, R_VMIXEL, (u16)(s_RevMask[core] & 0xFFFFu));
    spuWriteCore(core, R_VMIXEL + 2, (u16)((s_RevMask[core] >> 16) & 0xFFu));
    spuWriteCore(core, R_VMIXER, (u16)(s_RevMask[core] & 0xFFFFu));
    spuWriteCore(core, R_VMIXER + 2, (u16)((s_RevMask[core] >> 16) & 0xFFu));
}

static void spuApplyReverbPreset(int core, int mode, u16 depth)
{
    /* Standard PS2 libsd HALL preset (offsets in halfwords / 8, coefs signed 16-bit) */
    static const u16 hallAddrs[22] = {
        0x01A5, 0x0139, 0x0600, 0x0500, 0x04C0, 0x03B8, 0x03C0, 0x02E0,
        0x05F0, 0x04F0, 0x0460, 0x0360, 0x0300, 0x0200, 0x0220, 0x0140,
        0x0440, 0x0340, 0x01B0, 0x0140, 0x0120, 0x00C0
    };
    static const s16 hallCoefs[10] = {
        0x7E00, 0x5000, -0x4C00, 0x4800, -0x4400, -0x4000, 0x6000, 0x5000, 0x7FFF, 0x7FFF
    };
    u32 esa = core ? 0xF7000u : 0xEE000u;
    u32 eea = core ? 0xFFFFFu : 0xF6FFFu;
    u32 volBase = R_VOLUMES + (u32)core * 0x28u;
    u16 effDepth = (s_RevEnabled && mode > 0) ? depth : 0;

    s_RevDepth[core] = depth;
    spuWriteCore(core, R_ESA, (u16)(esa >> 16));
    spuWriteCore(core, R_ESA + 2, (u16)(esa & 0xFFFFu));
    spuWriteCore(core, R_EEA, (u16)(eea >> 16));
    for (int i = 0; i < 22; i++) {
        u32 a = (u32)hallAddrs[i] * 8u;
        spuWriteCore(core, R_REVERB + (u32)i * 4u, (u16)(a >> 16));
        spuWriteCore(core, R_REVERB + (u32)i * 4u + 2u, (u16)(a & 0xFFFFu));
    }
    for (int i = 0; i < 10; i++) {
        spuWrite(volBase + (u32)(10 + i) * 2u, (u16)hallCoefs[i]);
    }
    spuWrite(volBase + 4u, effDepth); /* EVOLL */
    spuWrite(volBase + 6u, effDepth); /* EVOLR */
    spuWriteCore(core, R_ATTR, (s_RevEnabled && mode > 0) ? 0xC080u : 0xC000u);
}

static void spuInitNative(void)
{
    int core;

    spuReset();
    s_RevMask[0] = s_RevMask[1] = 0;
    s_RevEnabled = 1;
    for (core = 0; core < 2; core++) {
        spuWriteCore(core, R_ATTR, 0xC080);       /* enable core + reverb write */
        spuWriteCore(core, R_VMIXL, 0xFFFF);      /* dry L voices 0..15 */
        spuWriteCore(core, R_VMIXL + 2, 0x00FF);  /* dry L voices 16..23 */
        spuWriteCore(core, R_VMIXR, 0xFFFF);      /* dry R voices 0..15 */
        spuWriteCore(core, R_VMIXR + 2, 0x00FF);  /* dry R voices 16..23 */
        spuWriteCore(core, R_VMIXEL, 0x0000);
        spuWriteCore(core, R_VMIXEL + 2, 0x0000);
        spuWriteCore(core, R_VMIXER, 0x0000);
        spuWriteCore(core, R_VMIXER + 2, 0x0000);
        /* MMIX: dry L/R (11,10) + wet L/R (9,8) + core 0 -> core 1 dry input (3,2) */
        spuWriteCore(core, R_MMIX, core ? 0x0F0C : 0x0F00);
        /* Master volume L/R = 0x3FFF (direct), Core0->Core1 input AVOL L/R = 0x3FFF */
        spuWrite(R_VOLUMES + (u32)core * 0x28 + 0, 0x3FFF);
        spuWrite(R_VOLUMES + (u32)core * 0x28 + 2, 0x3FFF);
        spuWrite(R_VOLUMES + (u32)core * 0x28 + 8, 0x3FFF);
        spuWrite(R_VOLUMES + (u32)core * 0x28 + 10, 0x3FFF);
        spuApplyReverbPreset(core, 5, core ? 0x3200 : 0x2800);
    }
}

/* ---- Wave Bank Manager ---- */

typedef struct NativeTone {
    u32 flags;
    u32 ssa;
    u32 lsa;
    u32 adsr;
    s32 pitchOff;
    u8 keyMax;
    u8 velMax;
    u8 vol;
    u8 pan;
    s8 unk18;
} NativeTone;

typedef struct WaveBank {
    int used;
    int slot;
    int waveId;
    u32 spuAddr;
    u32 spuSize;
    u32 numPrograms;
    u32 *progOff;     /* byte offsets relative to raw bank start */
    u8 *headerData;   /* copy of header + prog table + tone table (everything before ADPCM) */
    u32 headerSize;
} WaveBank;

static WaveBank s_Banks[MAX_WAVE_BANKS];
static u32 s_SpuCursor = SPU_MEM_START;
static u32 s_SpuDynamicBase = SPU_MEM_START;
static u32 s_WaveBaseSector;
static u32 s_MusicBaseSector;

static void detachBankFromTracks(const WaveBank *b);

static void freeBank(WaveBank *b)
{
    detachBankFromTracks(b);
    free(b->progOff);
    free(b->headerData);
    memset(b, 0, sizeof(*b));
}

static u32 allocSpuRam(u32 bytes, int resident)
{
    u32 aligned = (bytes + 0x3Fu) & ~0x3Fu;
    u32 addr;

    if (aligned == 0) {
        aligned = 0x40;
    }
    if (resident) {
        /* Place resident wave slots (e.g. slot 0 menu SE bank) at the bottom of SPU2 RAM */
        if (s_SpuDynamicBase + aligned <= SPU_MEM_END) {
            addr = s_SpuDynamicBase;
            s_SpuDynamicBase += aligned;
            if (s_SpuCursor < s_SpuDynamicBase) {
                s_SpuCursor = s_SpuDynamicBase;
            }
        } else {
            addr = SPU_MEM_START;
        }
    } else {
        if (s_SpuCursor < s_SpuDynamicBase) {
            s_SpuCursor = s_SpuDynamicBase;
        }
        if (s_SpuCursor + aligned > SPU_MEM_END) {
            /* Wrap back above resident banks */
            s_SpuCursor = (s_SpuDynamicBase + aligned <= SPU_MEM_END) ? s_SpuDynamicBase : SPU_MEM_START;
        }
        addr = s_SpuCursor;
        s_SpuCursor += aligned;
    }
    /* Evict any existing WaveBank whose SPU2 RAM range overlaps [addr, addr + aligned) */
    for (int i = 0; i < MAX_WAVE_BANKS; i++) {
        WaveBank *b = &s_Banks[i];
        if (!b->used) {
            continue;
        }
        if (b->spuAddr < addr + aligned && addr < b->spuAddr + b->spuSize) {
            freeBank(b);
        }
    }
    return addr;
}

static WaveBank *findBankById(int waveId)
{
    for (int i = 0; i < MAX_WAVE_BANKS; i++) {
        if (s_Banks[i].used && s_Banks[i].waveId == waveId) {
            return &s_Banks[i];
        }
    }
    return NULL;
}

static WaveBank *findBankBySlot(int slot)
{
    for (int i = 0; i < MAX_WAVE_BANKS; i++) {
        if (s_Banks[i].used && s_Banks[i].slot == slot) {
            return &s_Banks[i];
        }
    }
    return NULL;
}

static WaveBank *allocBankEntry(int slot, int waveId)
{
    WaveBank *b = findBankById(waveId);

    if (b) {
        if (slot >= 0) {
            b->slot = slot;
        }
        return b;
    }
    if (slot >= 0) {
        b = findBankBySlot(slot);
        if (b) {
            freeBank(b);
            return b;
        }
    }
    for (int i = 0; i < MAX_WAVE_BANKS; i++) {
        if (!s_Banks[i].used) {
            return &s_Banks[i];
        }
    }
    /* Evict oldest non-resident slot */
    freeBank(&s_Banks[MAX_WAVE_BANKS - 1]);
    return &s_Banks[MAX_WAVE_BANKS - 1];
}

static u32 loadWaveFromMemory(int slot, int waveId, const u8 *raw, u32 rawSize)
{
    u32 dataBytes, wordCount, recordCount, progTableBytes, headerSize, spuAddr;
    WaveBank *b;

    if (rawSize < 32 || rd16(raw) != 0x4457) { /* "WD" */
        return 0;
    }
    dataBytes = rd32(raw + 4);
    wordCount = rd32(raw + 8);
    recordCount = rd32(raw + 12);
    u64 progTableBytes64 = (((u64)wordCount + 3ull) & ~3ull) * 4ull;
    u64 headerSize64 = 32ull + progTableBytes64 + (u64)recordCount * 32ull;
    if (wordCount > 65536u || recordCount > 65536u || headerSize64 > rawSize || dataBytes > SPU_MEM_END - SPU_MEM_START) {
        return 0;
    }
    progTableBytes = (u32)progTableBytes64;
    headerSize = (u32)headerSize64;
    (void)progTableBytes;
    b = allocBankEntry(slot, waveId);
    if (b->used && b->waveId == waveId) {
        return b->spuAddr;
    }
    b->headerData = malloc(headerSize);
    b->progOff = wordCount ? malloc(wordCount * sizeof(u32)) : NULL;
    if (!b->headerData || (wordCount && !b->progOff)) {
        freeBank(b);
        return 0;
    }
    memcpy(b->headerData, raw, headerSize);
    for (u32 i = 0; i < wordCount; i++) {
        b->progOff[i] = rd32(raw + 32 + i * 4);
    }
    spuAddr = allocSpuRam(dataBytes, slot >= 0);
    if ((u64)headerSize + dataBytes <= rawSize) {
        spuUpload(spuAddr, raw + headerSize, dataBytes);
    }
    b->used = 1;
    b->slot = slot;
    b->waveId = waveId;
    b->spuAddr = spuAddr;
    b->spuSize = dataBytes;
    b->numPrograms = wordCount;
    b->headerSize = headerSize;
    return spuAddr;
}

static u32 loadWaveFromDisc(int slot, int waveId)
{
    WaveBank *existing = findBankById(waveId);
    u32 sectorOff, sector, sectors, totalBytes;
    u8 head[DISC_SECTOR];
    u8 *buf;
    u32 spuAddr;

    if (existing) {
        if (slot >= 0) {
            existing->slot = slot;
        }
        return existing->spuAddr;
    }
    if (waveId < 0 || (u32)waveId >= 0x5000 / 4) {
        return 0;
    }
    sectorOff = rd32(iopRam + BUF_WAVE_INFO_ADDR + (u32)waveId * 4);
    if (sectorOff == 0 && waveId != 0) {
        return 0;
    }
    sector = s_WaveBaseSector + sectorOff;
    if (ffxDiscRead(sector, 1, head) != 0 || rd16(head) != 0x4457) {
        return 0;
    }
    {
        u32 dataBytes = rd32(head + 4);
        u32 wordCount = rd32(head + 8);
        u32 recordCount = rd32(head + 12);
        u64 headerSize64 = 32ull + ((((u64)wordCount + 3ull) & ~3ull) * 4ull) + (u64)recordCount * 32ull;
        u64 totalBytes64 = headerSize64 + dataBytes;
        if (wordCount > 65536u || recordCount > 65536u || totalBytes64 > 2ull * 1024 * 1024) {
            return 0;
        }
        totalBytes = (u32)totalBytes64;
    }
    sectors = (totalBytes + DISC_SECTOR - 1) / DISC_SECTOR;
    buf = malloc((size_t)sectors * DISC_SECTOR);
    if (!buf) {
        return 0;
    }
    if (ffxDiscRead(sector, sectors, buf) != 0) {
        free(buf);
        return 0;
    }
    spuAddr = loadWaveFromMemory(slot, waveId, buf, sectors * DISC_SECTOR);
    free(buf);
    return spuAddr;
}

static int getTone(const WaveBank *bank, u32 prog, int note, int vel, NativeTone *out)
{
    u32 off, endOff;

    if (!bank || !bank->used || prog >= bank->numPrograms) {
        return 0;
    }
    off = bank->progOff[prog];
    endOff = (prog + 1 < bank->numPrograms && bank->progOff[prog + 1] > off && bank->progOff[prog + 1] <= bank->headerSize)
                 ? bank->progOff[prog + 1]
                 : bank->headerSize;
    /* Walk tone split records for this program until we find one matching note/vel (or last record) */
    while (off + 32 <= endOff) {
        const u8 *p = bank->headerData + off;
        NativeTone t;

        t.flags = rd32(p + 0);
        t.ssa = rd32(p + 4);
        t.lsa = rd32(p + 8);
        t.adsr = rd32(p + 12);
        t.pitchOff = (s32)rd32(p + 16);
        t.keyMax = p[20];
        t.velMax = p[21];
        t.vol = p[22];
        t.pan = p[23] & 0x7Fu;
        t.unk18 = (s8)p[24];
        if ((note <= (int)t.keyMax && vel <= (int)t.velMax) || off + 64 > endOff) {
            *out = t;
            return 1;
        }
        off += 32;
    }
    return 0;
}

/* ---- AKAO / SQS Sequencer ---- */

typedef struct SeqTrack {
    const u8 *ptr;
    const u8 *end;
    const u8 *loopPtr[4];
    int loopCount[4];
    int loopDepth;
    int waitCnt;
    WaveBank *bank;
    u32 prog;
    u8 lastNote;
    u8 lastVel;
    u8 lastToneVol;
    s32 vol;        /* 0..127 << 12 */
    s32 volStep;
    int volCnt;
    s32 exp;        /* 0..127 << 12 */
    s32 expStep;
    int expCnt;
    s32 pan;        /* 0..127 << 12 */
    s32 panStep;
    int panCnt;
    s8 transpose;
    s8 detune;      /* fine detune in 1/16 semitones (opcode 0x58/0x59) */
    s16 pitchBend;  /* -8192..+8191 */
    u8 bendRange;
    s32 pitchSlide;     /* current pitch slide offset in Q12 semitones */
    s32 pitchSlideStep; /* per-tick delta in Q12 semitones */
    int pitchSlideCnt;  /* remaining active slide ticks */
    int pitchSlideDur;  /* armed duration from opcode 0x2C */
    s8 pitchSlideSemi;  /* armed semitone delta from opcode 0x2C */
    u32 adsrMask;   /* bits set where ADSR fields were overridden by 0x31..0x38 */
    u32 adsrVal;    /* override values for masked bits */
    int core;       /* 0 for BGM, 1 for SE */
    u32 flags;
    int legato;     /* 0x2A tie/slur active: subsequent notes update pitch without re-triggering KON */
    int reverb;     /* 0x2E/0x2F track reverb send */
    int active;
    int seType;
    int seId;
    int seHandle;
    s32 seMasterVol;/* 0..127 << 12 (for SE tracks) */
    s32 seMasterVolStep;
    int seMasterVolCnt;
    int seFadeOutStop;
    s32 seMasterPan;/* 0..127 << 12 */
} SeqTrack;

typedef struct VoiceAlloc {
    SeqTrack *owner;
    int note;
    int vel;
    int toneVol;
    int tonePan;
    s32 pitchOff;
    int released;
    u32 age;
    u32 startTick;
} VoiceAlloc;

static VoiceAlloc s_VoicePool[2][24];
static u32 s_VoiceAgeCounter;

typedef struct BgmSeq {
    int active;
    int bgmId;
    u8 *data;
    u32 dataSize;
    WaveBank *bank;
    SeqTrack tracks[MAX_BGM_TRACKS];
    int numTracks;
    u32 ppqn;       /* ticks per quarter note from BGM header (+14), default 48 */
    s32 tempo;      /* BPM in Q12, default 120 << 12 */
    s64 tempoAcc;
    s32 masterVol;  /* 0..127 << 12 */
    s32 masterVolStep;
    int masterVolCnt;
    int fadeOutStop;
    s32 masterPan;
    int muted;
} BgmSeq;

typedef struct SepEntry {
    int used;
    int id;
    u8 *data;
    u32 size;
} SepEntry;

static BgmSeq s_Bgm[MAX_BGM_SLOTS];
static SeqTrack s_SeTracks[MAX_SE_TRACKS];

static void detachBankFromTracks(const WaveBank *b)
{
    for (int s = 0; s < MAX_BGM_SLOTS; s++) {
        for (int i = 0; i < MAX_BGM_TRACKS; i++) {
            if (s_Bgm[s].tracks[i].bank == b) {
                s_Bgm[s].tracks[i].bank = NULL;
            }
        }
    }
    for (int i = 0; i < MAX_SE_TRACKS; i++) {
        if (s_SeTracks[i].bank == b) {
            s_SeTracks[i].bank = NULL;
        }
    }
}
static u8 *s_SebData;
static u32 s_SebSize;
static SepEntry s_Seps[MAX_SEP_SLOTS];
static u8 *s_StagedBgmData;
static u32 s_StagedBgmSize;
static int s_StagedBgmId = -1;
static int s_GlobalMuteFlags;

static u32 readVlq(const u8 **pp, const u8 *end)
{
    u32 v = 0;

    while (*pp < end) {
        u8 b = *(*pp)++;
        v = (v << 7) | (b & 0x7Fu);
        if (!(b & 0x80u)) {
            break;
        }
    }
    return v;
}

static u16 calcSpuPitch(int note, s32 pitchOff, int transpose, int detune, s16 bend, u8 bendRange, s32 pitchSlide)
{
    /* pitchOff is a signed Q8.24 semitone offset relative to MIDI note 60 (C4). */
    double semi = (double)(note - 60) + (double)transpose + ((double)detune / 16.0) +
                  ((double)pitchOff / 16777216.0) +
                  ((double)bend / 8192.0) * (double)(bendRange ? bendRange : 2) +
                  ((double)pitchSlide / 4096.0);
    double p = 4096.0 * pow(2.0, semi / 12.0);

    if (p < 1.0) p = 1.0;
    if (p > 16383.0) p = 16383.0;
    return (u16)p;
}

static void applyVoiceVol(int core, int hwVoice, int vel, int toneVol, int tonePan, int trkVol, int trkExp, int masterVol, int trkPan, int muted)
{
    u16 vl = 0, vr = 0;

    if (!muted) {
        /* Match IOPSOUND.IRX voice gain: ~0x2FFF max for BGM (Core 0), ~5900 for SE (Core 1). */
        double maxVol = core ? 5900.0 : 12287.0;
        double gain = ((double)vel / 127.0) * ((double)(toneVol ? toneVol : 127) / 127.0) *
                      ((double)trkVol / 127.0) * ((double)trkExp / 127.0) * ((double)masterVol / 127.0);
        int effPan = trkPan + (tonePan - 64);
        double lGain, rGain;
        double l, r;

        if (effPan < 0) effPan = 0;
        if (effPan > 127) effPan = 127;
        /* Both 63 (0x3F, SEP_PAN_CENTER) and 64 (0x40) are exact center (L == R). */
        if (effPan <= 63) {
            lGain = 1.0;
            rGain = (double)effPan / 63.0;
        } else {
            lGain = (double)(127 - effPan) / 63.0;
            rGain = 1.0;
        }
        l = gain * lGain * maxVol;
        r = gain * rGain * maxVol;

        if (l > 16383.0) l = 16383.0;
        if (r > 16383.0) r = 16383.0;
        vl = (u16)(l + 0.5);
        vr = (u16)(r + 0.5);
    }
    spuSetVoiceReg(core, hwVoice, 0, vl);
    spuSetVoiceReg(core, hwVoice, 1, vr);
}

static u32 s_TickClock;

static int allocHwVoice(int core)
{
    int best = 0;
    int bestScore = -1;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        u16 envx = spuRead((u32)core * 0x400 + (u32)v * 16 + 10); /* ENVX */
        int score;

        if (!va->owner || (envx == 0 && (s_TickClock - va->startTick) >= 2)) {
            return v;
        }
        /* Prefer released voices over held voices, and older voices over newer ones */
        score = (va->released ? 1000000 : 0) + (int)(s_VoiceAgeCounter - va->age);
        if (score > bestScore) {
            bestScore = score;
            best = v;
        }
    }
    return best;
}

static void updateTrackVoicesVol(SeqTrack *t, int masterVol, int muted)
{
    int core = t->core;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        if (va->owner == t) {
            applyVoiceVol(core, v, va->vel, va->toneVol, va->tonePan,
                          t->vol >> 12, t->exp >> 12, masterVol, t->pan >> 12, muted);
        }
    }
}

static void updateTrackVoicesPitch(SeqTrack *t)
{
    int core = t->core;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        if (va->owner == t && !va->released) {
            u16 p = calcSpuPitch(va->note, va->pitchOff, t->transpose, t->detune,
                                 t->pitchBend, t->bendRange, t->pitchSlide);
            spuSetVoiceReg(core, v, 2, p);
        }
    }
}

static void trackNoteOn(SeqTrack *t, int masterVol, int muted)
{
    NativeTone tone;
    u16 pitch;
    u32 adsr;
    int v;
    VoiceAlloc *va;

    if (!t->bank || !getTone(t->bank, t->prog, t->lastNote, t->lastVel, &tone)) {
        return;
    }
    t->pitchSlide = 0;
    if (t->pitchSlideDur > 0) {
        t->pitchSlideCnt = t->pitchSlideDur;
        t->pitchSlideStep = ((s32)t->pitchSlideSemi << 12) / t->pitchSlideDur;
        t->pitchSlideDur = 0;
    } else {
        t->pitchSlideCnt = 0;
        t->pitchSlideStep = 0;
    }
    if (t->legato) {
        for (int i = 0; i < 24; i++) {
            VoiceAlloc *ea = &s_VoicePool[t->core][i];
            if (ea->owner == t && !ea->released) {
                u16 p = calcSpuPitch(t->lastNote, ea->pitchOff, t->transpose, t->detune,
                                     t->pitchBend, t->bendRange, t->pitchSlide);
                ea->note = t->lastNote;
                spuSetVoiceReg(t->core, i, 2, p);
                return;
            }
        }
    }
    v = allocHwVoice(t->core);
    va = &s_VoicePool[t->core][v];
    va->owner = t;
    va->note = t->lastNote;
    va->vel = t->lastVel;
    va->toneVol = tone.vol;
    va->tonePan = tone.pan;
    va->pitchOff = tone.pitchOff;
    va->released = 0;
    va->age = ++s_VoiceAgeCounter;
    va->startTick = s_TickClock;

    pitch = calcSpuPitch(t->lastNote, tone.pitchOff, t->transpose, t->detune,
                         t->pitchBend, t->bendRange, t->pitchSlide);
    adsr = (tone.adsr & ~t->adsrMask) | (t->adsrVal & t->adsrMask);
    t->lastToneVol = tone.vol;
    {
        u32 ssaByte = t->bank->spuAddr + tone.ssa;
        u32 lsaByte = ssaByte + tone.lsa;

        spuSetVoiceAddr(t->core, v, ssaByte, lsaByte);
        spuSetVoiceReg(t->core, v, 2, pitch);
        spuSetVoiceReg(t->core, v, 3, (u16)(adsr & 0xFFFFu));
        spuSetVoiceReg(t->core, v, 4, (u16)(adsr >> 16));
        spuSetVoiceReverb(t->core, v, t->reverb);
        applyVoiceVol(t->core, v, t->lastVel, tone.vol, tone.pan, t->vol >> 12, t->exp >> 12, masterVol, t->pan >> 12, muted);
        spuKeyOn(t->core, 1u << v);
        if (tone.lsa != 0) {
            spuSetVoiceLoop(t->core, v, lsaByte);
        }
    }
}

static void trackNoteOff(SeqTrack *t)
{
    int core = t->core;
    u32 mask = 0;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        if (va->owner == t && !va->released) {
            va->released = 1;
            mask |= (1u << v);
        }
    }
    if (mask) {
        spuKeyOff(core, mask);
    }
}

static void trackNoteOffByNote(SeqTrack *t, int note)
{
    int core = t->core;
    u32 mask = 0;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        if (va->owner == t && !va->released && va->note == note) {
            va->released = 1;
            mask |= (1u << v);
        }
    }
    if (mask) {
        spuKeyOff(core, mask);
    } else {
        trackNoteOff(t);
    }
}

static void execOpcode(BgmSeq *seq, SeqTrack *t, int masterVol, int muted)
{
    u8 cmd;

    if (!t->ptr || t->ptr >= t->end) {
        t->ptr = NULL;
        t->active = 0;
        return;
    }
    cmd = *t->ptr++;
    if (cmd & 0x80u) {
        cmd = 0;
    }
    switch (cmd) {
    case 0x00: /* End of track */
        trackNoteOff(t);
        t->ptr = NULL;
        t->active = 0;
        return;
    case 0x30: /* ADSR reset */
        t->adsrMask = 0;
        t->adsrVal = 0;
        break;
    case 0x31: /* ADSR Attack Rate */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++ & 0x7Fu;
            t->adsrMask |= 0x00007F00u;
            t->adsrVal = (t->adsrVal & ~0x00007F00u) | (v << 8);
        }
        break;
    case 0x32: /* ADSR Decay Rate */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++ & 0x0Fu;
            t->adsrMask |= 0x000000F0u;
            t->adsrVal = (t->adsrVal & ~0x000000F0u) | (v << 4);
        }
        break;
    case 0x33: /* ADSR Sustain Level */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++ & 0x0Fu;
            t->adsrMask |= 0x0000000Fu;
            t->adsrVal = (t->adsrVal & ~0x0000000Fu) | v;
        }
        break;
    case 0x34: /* ADSR Sustain Rate */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++ & 0x7Fu;
            t->adsrMask |= 0x1FC00000u; /* adsr2 bits 12..6 */
            t->adsrVal = (t->adsrVal & ~0x1FC00000u) | (v << 22);
        }
        break;
    case 0x35: /* ADSR Release Rate */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++ & 0x1Fu;
            t->adsrMask |= 0x001F0000u;
            t->adsrVal = (t->adsrVal & ~0x001F0000u) | (v << 16);
        }
        break;
    case 0x36: /* ADSR Attack Mode */
        if (t->ptr < t->end) {
            u32 v = (*t->ptr++ >> 2) & 1u;
            t->adsrMask |= 0x00008000u;
            t->adsrVal = (t->adsrVal & ~0x00008000u) | (v << 15);
        }
        break;
    case 0x37: /* ADSR Sustain Mode */
        if (t->ptr < t->end) {
            u32 v = *t->ptr++;
            u32 m = ((v & 4u) << 29) | ((v & 2u) << 29);
            t->adsrMask |= 0xC0000000u;
            t->adsrVal = (t->adsrVal & ~0xC0000000u) | m;
        }
        break;
    case 0x38: /* ADSR Release Mode */
        if (t->ptr < t->end) {
            u32 v = (*t->ptr++ >> 2) & 1u;
            t->adsrMask |= 0x00200000u;
            t->adsrVal = (t->adsrVal & ~0x00200000u) | (v << 21);
        }
        break;
    case 0x01: /* Measure marker */
    case 0x03: /* NOP */
    case 0x29: /* Portamento/legato off */
        t->legato = 0;
        break;
    case 0x2A: /* Portamento/legato on */
        t->legato = 1;
        break;
    case 0x2B: /* Portamento switch */
    case 0x2E: /* Reverb off */
        t->reverb = 0;
        for (int i = 0; i < 24; i++) {
            if (s_VoicePool[t->core][i].owner == t) {
                spuSetVoiceReverb(t->core, i, 0);
            }
        }
        break;
    case 0x2F: /* Reverb on */
        t->reverb = 1;
        for (int i = 0; i < 24; i++) {
            if (s_VoicePool[t->core][i].owner == t) {
                spuSetVoiceReverb(t->core, i, 1);
            }
        }
        break;
    case 0x41: case 0x49: case 0x51: /* LFO off */
    case 0x60: case 0x61: case 0x64: case 0x65: case 0x68: case 0x69:
    case 0x7F:
        break;
    case 0x02: /* Replay point */
        break;
    case 0x04: /* Loop start */
        if (t->loopDepth < 4) {
            t->loopPtr[t->loopDepth] = t->ptr;
            t->loopCount[t->loopDepth] = 0;
            t->loopDepth++;
        }
        break;
    case 0x05: /* Loop end */
        if (t->ptr < t->end) {
            u8 max = *t->ptr++;
            if (t->loopDepth > 0) {
                int d = t->loopDepth - 1;
                t->loopCount[d]++;
                if (max == 0 || t->loopCount[d] < max) {
                    t->ptr = t->loopPtr[d];
                } else {
                    t->loopDepth--;
                }
            }
        }
        break;
    case 0x06: /* Loop jump */
        if (t->loopDepth > 0) {
            t->ptr = t->loopPtr[t->loopDepth - 1];
        }
        break;
    case 0x08: /* Tempo set */
        if (t->ptr < t->end) {
            u8 val = *t->ptr++;
            if (seq && val) {
                seq->tempo = (s32)val << 12;
            }
        }
        break;
    case 0x09: /* Tempo slide */
        if (t->ptr + 2 <= t->end) {
            u8 target = t->ptr[1];
            t->ptr += 2;
            if (seq && target) {
                seq->tempo = (s32)target << 12;
            }
        }
        break;
    case 0x0A: case 0x0D: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
    case 0x42: case 0x44: case 0x46: case 0x4A: case 0x4C: case 0x4E: case 0x52: case 0x54: case 0x56:
    case 0x6C: case 0x70: case 0x71: case 0x79:
        if (t->ptr < t->end) t->ptr++;
        break;
    case 0x0B: case 0x0C: case 0x39: case 0x47: case 0x4F: case 0x62: case 0x78:
        if (t->ptr + 2 <= t->end) t->ptr += 2;
        else t->ptr = t->end;
        break;
    case 0x10: /* Note on (repeat) */
        trackNoteOn(t, masterVol, muted);
        break;
    case 0x11: /* Note on (note, vel) */
        if (t->ptr + 2 <= t->end) {
            t->lastNote = *t->ptr++;
            t->lastVel = *t->ptr++;
            trackNoteOn(t, masterVol, muted);
        }
        break;
    case 0x12: /* Note on (note) */
        if (t->ptr < t->end) {
            t->lastNote = *t->ptr++;
            trackNoteOn(t, masterVol, muted);
        }
        break;
    case 0x13: /* Note on (vel) */
        if (t->ptr < t->end) {
            t->lastVel = *t->ptr++;
            trackNoteOn(t, masterVol, muted);
        }
        break;
    case 0x18: /* Note off */
        trackNoteOff(t);
        break;
    case 0x19: /* Note off (note, vel) */
        if (t->ptr + 2 <= t->end) {
            t->lastNote = t->ptr[0];
            t->ptr += 2;
        }
        trackNoteOffByNote(t, t->lastNote);
        break;
    case 0x1A: /* Note off (note) */
        if (t->ptr < t->end) t->lastNote = *t->ptr++;
        trackNoteOffByNote(t, t->lastNote);
        break;
    case 0x1B: /* Note off (vel) */
        if (t->ptr < t->end) t->ptr++;
        trackNoteOff(t);
        break;
    case 0x20: /* Program change */
        if (t->ptr < t->end) {
            t->prog = *t->ptr++;
        }
        break;
    case 0x21: /* Bank slot + Program change */
        if (t->ptr + 2 <= t->end) {
            u8 slot = *t->ptr++;
            u8 prog = *t->ptr++;
            WaveBank *b = findBankBySlot(slot);
            if (b) {
                t->bank = b;
            }
            t->prog = prog;
        }
        break;
    case 0x22: /* Volume */
        if (t->ptr < t->end) {
            t->vol = (s32)(*t->ptr++ & 0x7Fu) << 12;
            t->volCnt = 0;
        }
        break;
    case 0x23: /* Volume slide */
        {
            u32 cnt = readVlq(&t->ptr, t->end);
            if (t->ptr < t->end) {
                s32 target = (s32)(*t->ptr++ & 0x7Fu) << 12;
                if (cnt > 0) {
                    t->volCnt = (int)cnt;
                    t->volStep = (target - t->vol) / (s32)cnt;
                } else {
                    t->vol = target;
                    t->volCnt = 0;
                }
            }
        }
        break;
    case 0x24: /* Expression */
        if (t->ptr < t->end) {
            t->exp = (s32)(*t->ptr++ & 0x7Fu) << 12;
            t->expCnt = 0;
        }
        break;
    case 0x25: /* Expression slide */
        {
            u32 cnt = readVlq(&t->ptr, t->end);
            if (t->ptr < t->end) {
                s32 target = (s32)(*t->ptr++ & 0x7Fu) << 12;
                if (cnt > 0) {
                    t->expCnt = (int)cnt;
                    t->expStep = (target - t->exp) / (s32)cnt;
                } else {
                    t->exp = target;
                    t->expCnt = 0;
                }
            }
        }
        break;
    case 0x26: /* Pan */
        if (t->ptr < t->end) {
            t->pan = (s32)((s8)*t->ptr++ + 64) << 12;
            if (t->pan < 0) t->pan = 0;
            if (t->pan > (127 << 12)) t->pan = 127 << 12;
            t->panCnt = 0;
        }
        break;
    case 0x27: /* Pan slide */
        {
            u32 cnt = readVlq(&t->ptr, t->end);
            if (t->ptr < t->end) {
                s32 target = (s32)((s8)*t->ptr++ + 64) << 12;
                if (target < 0) target = 0;
                if (target > (127 << 12)) target = 127 << 12;
                if (cnt > 0) {
                    t->panCnt = (int)cnt;
                    t->panStep = (target - t->pan) / (s32)cnt;
                } else {
                    t->pan = target;
                    t->panCnt = 0;
                }
            }
        }
        break;
    case 0x28: /* Portamento time */
        (void)readVlq(&t->ptr, t->end);
        break;
    case 0x2C: /* Pitch slide (duration VLQ, semitones s8) */
        {
            u32 dur = readVlq(&t->ptr, t->end);
            if (t->ptr < t->end) {
                s8 semi = (s8)*t->ptr++;
                t->pitchSlideDur = (int)dur;
                t->pitchSlideSemi = semi;
            }
        }
        break;
    case 0x43: case 0x45: case 0x4B: case 0x4D: case 0x53: case 0x55: /* LFO slides */
        (void)readVlq(&t->ptr, t->end);
        if (t->ptr < t->end) t->ptr++;
        break;
    case 0x40: case 0x48: case 0x50: /* LFO setup (3 bytes) */
        if (t->ptr + 3 <= t->end) t->ptr += 3;
        else t->ptr = t->end;
        break;
    case 0x58: /* Fine detune set */
        if (t->ptr < t->end) {
            t->detune = (s8)*t->ptr++;
            updateTrackVoicesPitch(t);
        }
        break;
    case 0x59: /* Fine detune add */
        if (t->ptr < t->end) {
            t->detune = (s8)(t->detune + (s8)*t->ptr++);
            updateTrackVoicesPitch(t);
        }
        break;
    case 0x5A: /* Transpose set */
        if (t->ptr < t->end) {
            t->transpose = (s8)*t->ptr++;
            updateTrackVoicesPitch(t);
        }
        break;
    case 0x5B: /* Transpose add */
        if (t->ptr < t->end) {
            t->transpose = (s8)(t->transpose + (s8)*t->ptr++);
            updateTrackVoicesPitch(t);
        }
        break;
    case 0x5C: /* Pitch bend */
        if (t->ptr + 2 <= t->end) {
            int v = (t->ptr[0] + (t->ptr[1] << 7)) - 8192;
            t->ptr += 2;
            t->pitchBend = (s16)v;
            updateTrackVoicesPitch(t);
        }
        break;
    case 0x5D: /* Pitch bend range */
        if (t->ptr < t->end) t->bendRange = *t->ptr++;
        break;
    default:
        break;
    }
}

static void tickTrack(BgmSeq *seq, SeqTrack *t, int masterVol, int muted, int volDirty)
{
    int guard = 0;
    int dirty = volDirty;

    if (!t->active || !t->ptr) {
        return;
    }
    if (t->volCnt > 0) { t->vol += t->volStep; t->volCnt--; dirty = 1; }
    if (t->expCnt > 0) { t->exp += t->expStep; t->expCnt--; dirty = 1; }
    if (t->panCnt > 0) { t->pan += t->panStep; t->panCnt--; dirty = 1; }
    if (dirty) {
        updateTrackVoicesVol(t, masterVol, muted);
    }
    if (t->pitchSlideCnt > 0) {
        t->pitchSlide += t->pitchSlideStep;
        t->pitchSlideCnt--;
        updateTrackVoicesPitch(t);
    }
    t->waitCnt--;
    while (t->active && t->ptr && t->waitCnt <= 0 && guard++ < 64) {
        execOpcode(seq, t, masterVol, muted);
        if (!t->active || !t->ptr) {
            break;
        }
        t->waitCnt += (int)readVlq(&t->ptr, t->end);
    }
}

/* ---- Mod BGM / Voice audio streams ---- */

static FfxModAudioStream *s_ModBgm;
static int s_ModBgmId = -1;

static void releaseTrackVoices(SeqTrack *t)
{
    int core = t->core;
    u32 mask = 0;

    for (int v = 0; v < 24; v++) {
        VoiceAlloc *va = &s_VoicePool[core][v];
        if (va->owner == t) {
            if (!va->released) {
                mask |= (1u << v);
            }
            va->owner = NULL;
            va->released = 1;
        }
    }
    if (mask) {
        spuKeyOff(core, mask);
    }
}

static void stopBgmSlot(int slot)
{
    BgmSeq *b = &s_Bgm[slot];

    if (b->active) {
        for (int i = 0; i < b->numTracks; i++) {
            releaseTrackVoices(&b->tracks[i]);
        }
        free(b->data);
        memset(b, 0, sizeof(*b));
    }
    if (slot == 0 && s_ModBgm) {
        ffxModAudioClose(s_ModBgm);
        s_ModBgm = NULL;
        s_ModBgmId = -1;
    }
}

static void startBgmFromData(int slot, int bgmId, const u8 *raw, u32 size)
{
    BgmSeq *b = &s_Bgm[slot];
    u8 trackCount;
    s16 bankId;
    u16 ppqn;
    const u8 *p;
    WaveBank *bank;

    stopBgmSlot(slot);
    if (size < 36) {
        return;
    }
    bankId = (s16)rd16(raw + 6);
    trackCount = raw[8];
    ppqn = rd16(raw + 14);
    if (trackCount == 0 || trackCount > MAX_BGM_TRACKS) {
        trackCount = trackCount > MAX_BGM_TRACKS ? MAX_BGM_TRACKS : 1;
    }
    bank = findBankById(bankId);
    if (!bank) {
        loadWaveFromDisc(-1, bankId);
        bank = findBankById(bankId);
    }
    b->data = malloc(size);
    if (!b->data) {
        return;
    }
    memcpy(b->data, raw, size);
    b->dataSize = size;
    b->bgmId = bgmId;
    b->bank = bank;
    b->numTracks = trackCount;
    b->ppqn = ppqn ? ppqn : 48;
    b->tempo = 120 << 12;
    b->masterVol = 127 << 12;
    b->active = 1;

    p = b->data + 32;
    for (int i = 0; i < trackCount; i++) {
        SeqTrack *t = &b->tracks[i];
        u32 len;

        if (p + 4 > b->data + size) {
            break;
        }
        len = rd32(p);
        p += 4;
        if (p + len > b->data + size) {
            len = (u32)(b->data + size - p);
        }
        memset(t, 0, sizeof(*t));
        t->ptr = p;
        t->end = p + len;
        p += len;
        t->waitCnt = (int)readVlq(&t->ptr, t->end) + 1;
        t->bank = bank;
        t->vol = 127 << 12;
        t->exp = 127 << 12;
        t->pan = 64 << 12;
        t->bendRange = 2;
        t->core = 0;
        t->active = 1;
    }

    /* Check for custom BGM replacement in mods/audio/ */
    if (slot == 0 && bgmId >= 0) {
        FfxModAudioStream *mod = ffxModAudioOpen(bgmId, 0, 1);
        if (mod) {
            s_ModBgm = mod;
            s_ModBgmId = bgmId;
            b->muted = 1;
            ffxLog("sound(native): using modded BGM track %d", bgmId);
        }
    }
}

static int loadBgmById(int bgmId)
{
    u32 sectorOff, size, sector, sectors;
    u8 *buf;

    if (bgmId < 0 || (u32)bgmId >= 0x800 / 8) {
        return -1;
    }
    sectorOff = rd32(iopRam + BUF_MUSIC_INFO_ADDR + (u32)bgmId * 8);
    size = rd32(iopRam + BUF_MUSIC_INFO_ADDR + (u32)bgmId * 8 + 4);
    if (!size || size > 0xFFFF) {
        return -1;
    }
    sector = s_MusicBaseSector + sectorOff;
    sectors = (size + DISC_SECTOR - 1) / DISC_SECTOR;
    buf = malloc((size_t)sectors * DISC_SECTOR);
    if (!buf) {
        return -1;
    }
    if (ffxDiscRead(sector, sectors, buf) != 0) {
        free(buf);
        return -1;
    }
    free(s_StagedBgmData);
    s_StagedBgmData = buf;
    s_StagedBgmSize = size;
    s_StagedBgmId = bgmId;
    /* Pre-load the BGM's wave bank from disc */
    if (size >= 8) {
        s16 bankId = (s16)rd16(buf + 6);
        if (bankId >= 0) {
            loadWaveFromDisc(-1, bankId);
        }
    }
    return 0;
}

static void playBgmById(int bgmId)
{
    if (s_StagedBgmId != bgmId || !s_StagedBgmData) {
        if (loadBgmById(bgmId) != 0 && !s_StagedBgmData) {
            return;
        }
    }
    if (s_StagedBgmData && s_StagedBgmSize >= 36) {
        startBgmFromData(0, bgmId, s_StagedBgmData, s_StagedBgmSize);
    }
}

/* ---- SE Block / Separate SE Playback ---- */

static SeqTrack *allocSeTrack(void)
{
    for (int i = 0; i < MAX_SE_TRACKS; i++) {
        if (!s_SeTracks[i].active) {
            return &s_SeTracks[i];
        }
    }
    /* Evict oldest SE track (slot 0) */
    releaseTrackVoices(&s_SeTracks[0]);
    memset(&s_SeTracks[0], 0, sizeof(s_SeTracks[0]));
    return &s_SeTracks[0];
}

static void startSeTracks(const u8 *entry, u32 entryMax, int seType, int handle, int seId, int pan, int vol)
{
    u8 numTracks;
    u32 pos;
    WaveBank *bank;

    if (!entry || entryMax < 7) {
        return;
    }
    numTracks = entry[0];
    if (numTracks == 0 || numTracks > MAX_SE_TRACKS) {
        return;
    }
    pos = 5u + (u32)numTracks * 2u;
    if (pos > entryMax) {
        return;
    }
    {
        u16 waveId = rd16(entry + 1);
        if (waveId != 0) {
            bank = findBankById((int)waveId);
            if (!bank) {
                loadWaveFromDisc(-1, (int)waveId);
                bank = findBankById((int)waveId);
            }
        } else {
            bank = findBankBySlot(0);
            if (!bank) {
                loadWaveFromDisc(0, 0);
                bank = findBankBySlot(0);
            }
        }
    }
    for (int i = 0; i < (int)numTracks; i++) {
        u16 tlen = rd16(entry + 5 + i * 2) & 0x7FFFu;
        SeqTrack *t;

        if (pos + tlen > entryMax) {
            break;
        }
        t = allocSeTrack();
        memset(t, 0, sizeof(*t));
        t->ptr = entry + pos;
        t->end = entry + pos + tlen;
        pos += tlen;
        t->waitCnt = (int)readVlq(&t->ptr, t->end) + 1;
        t->bank = bank;
        t->lastVel = 127;
        t->vol = 127 << 12;
        t->exp = 127 << 12;
        t->pan = (s32)(pan & 0x7Fu) << 12;
        t->bendRange = 2;
        t->core = 1;
        t->seType = seType;
        t->seId = seId;
        t->seHandle = handle;
        t->seMasterVol = (s32)(vol & 0x7Fu) << 12;
        t->seMasterPan = (s32)(pan & 0x7Fu) << 12;
        t->active = 1;
    }
}

static void startSe(int type, int handle, int seId, int pan, int vol)
{
    if (type == 0) {
        /* SeBlock ("SeBlock ", u16 unk, u16 count, u32 size, u32 offs[count], data...) */
        u32 count, dataBase, off;

        if (!s_SebData || s_SebSize < 20) {
            return;
        }
        count = rd16(s_SebData + 10);
        if (count == 0 || (u32)seId >= count) {
            return;
        }
        dataBase = 16u + count * 4u;
        if (dataBase >= s_SebSize) {
            return;
        }
        off = rd32(s_SebData + 16u + (u32)seId * 4u);
        if (off == 0xFFFFFFFFu || dataBase + off >= s_SebSize) {
            return;
        }
        startSeTracks(s_SebData + dataBase + off, s_SebSize - (dataBase + off), type, handle, seId, pan, vol);
    } else if (type == 1) {
        /* Separate SE ("SeSep   ", u32 id, u32 size, track block at +16) */
        for (int i = 0; i < MAX_SEP_SLOTS; i++) {
            if (s_Seps[i].used && s_Seps[i].id == seId && s_Seps[i].data && s_Seps[i].size >= 24) {
                if ((memcmp(s_Seps[i].data, "SeSep   ", 8) == 0 || memcmp(s_Seps[i].data, "SEP ", 4) == 0) &&
                    s_Seps[i].size > 23) {
                    startSeTracks(s_Seps[i].data + 16, s_Seps[i].size - 16, type, handle, seId, pan, vol);
                } else {
                    startSeTracks(s_Seps[i].data, s_Seps[i].size, type, handle, seId, pan, vol);
                }
                break;
            }
        }
    }
}

static void stopSe(int type, int seId)
{
    for (int i = 0; i < MAX_SE_TRACKS; i++) {
        SeqTrack *t = &s_SeTracks[i];
        if (!t->active) {
            continue;
        }
        if ((type < 0 || t->seType == type) && (seId < 0 || t->seId == seId || t->seHandle == seId)) {
            releaseTrackVoices(t);
            t->active = 0;
        }
    }
}

/* ---- VS / VAG Voice & Battle ADPCM Streamer ---- */

typedef struct VsStream {
    int standby;
    int active;
    int stereo;
    int fromRam;
    u32 baseSector;
    u32 ramAddr;
    u32 totalSectors;
    u32 curSector;
    u16 pitch;          /* 4096 = 48000 Hz */
    u32 phaseFrac;      /* 20.12 fixed point sample index in current sector */
    u32 totalSecSamples;/* decoded samples in current sector (126 * 28 = 3528 mono, or 1764 stereo) */
    s16 pcmL[126 * 28];
    s16 pcmR[126 * 28];
    s32 old1L, old2L, old1R, old2R;
    int vol;            /* 0..127 */
    int pan;            /* 0..127 */
    FfxModAudioStream *mod;
} VsStream;

static VsStream s_Voice;

static void decodeAdpcmBlock(const u8 *blk, s16 *out, s32 *old1, s32 *old2)
{
    static const s32 filters[8][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
    int shift = blk[0] & 15;
    const s32 *f = filters[(blk[0] >> 4) & 7];

    if (shift > 12) shift = 9;
    for (int i = 0; i < 28; i++) {
        s32 nibble = (blk[2 + (i >> 1)] >> ((i & 1) * 4)) & 15;
        s32 x = (s32)(s16)(nibble << 12) >> shift;

        x = clamp16(x + ((*old1 * f[0] + *old2 * f[1] + 32) >> 6));
        *old2 = *old1;
        *old1 = x;
        out[i] = (s16)x;
    }
}

static int loadNextVoiceSector(VsStream *vs)
{
    u8 sec[DISC_SECTOR];

    if (vs->curSector >= vs->totalSectors) {
        return 0;
    }
    if (vs->fromRam) {
        u32 off = vs->ramAddr + vs->curSector * DISC_SECTOR;
        if (off + DISC_SECTOR > IOP_RAM) {
            return 0;
        }
        memcpy(sec, iopRam + off, DISC_SECTOR);
    } else {
        if (ffxDiscRead(vs->baseSector + vs->curSector, 1, sec) != 0) {
            return 0;
        }
    }
    vs->curSector++;
    if (vs->stereo) {
        /* Interleaved stereo: 63 blocks L, 63 blocks R (each block 16 bytes, after 32-byte header) */
        for (int b = 0; b < 63; b++) {
            decodeAdpcmBlock(sec + 32 + b * 16, vs->pcmL + b * 28, &vs->old1L, &vs->old2L);
            decodeAdpcmBlock(sec + 32 + (63 + b) * 16, vs->pcmR + b * 28, &vs->old1R, &vs->old2R);
        }
        vs->totalSecSamples = 63 * 28;
    } else {
        for (int b = 0; b < 126; b++) {
            decodeAdpcmBlock(sec + 32 + b * 16, vs->pcmL + b * 28, &vs->old1L, &vs->old2L);
        }
        memcpy(vs->pcmR, vs->pcmL, 126 * 28 * sizeof(s16));
        vs->totalSecSamples = 126 * 28;
    }
    vs->phaseFrac = 0;
    return 1;
}

static void stopVoice(void)
{
    if (s_Voice.mod) {
        ffxModAudioClose(s_Voice.mod);
        s_Voice.mod = NULL;
    }
    s_Voice.active = 0;
    s_Voice.standby = 0;
}

static void voiceStandbySector(u32 sector)
{
    u8 head[DISC_SECTOR];

    stopVoice();
    memset(&s_Voice, 0, sizeof(s_Voice));
    s_Voice.vol = 127;
    s_Voice.pan = 64;
    s_Voice.pitch = 4096;
    /* Check audio mod first */
    s_Voice.mod = ffxModAudioOpen(-1, sector, 0);
    if (s_Voice.mod) {
        s_Voice.standby = 1;
        s_Voice.baseSector = sector;
        ffxLog("sound(native): using modded voice stream for sector 0x%X", sector);
        return;
    }
    if (ffxDiscRead(sector, 1, head) != 0) {
        return;
    }
    s_Voice.baseSector = sector;
    s_Voice.fromRam = 0;
    s_Voice.stereo = (rd32(head + 4) & 1u) != 0;
    s_Voice.totalSectors = rd32(head + 12);
    s_Voice.pitch = rd16(head + 16);
    if (s_Voice.pitch == 0 || s_Voice.pitch > 0x3FFF) {
        s_Voice.pitch = 4096;
    }
    if (s_Voice.totalSectors > 0 && s_Voice.totalSectors < 100000) {
        s_Voice.standby = 1;
    }
}

static void voiceStartRam(int slot, int vol, int pan)
{
    u32 ramAddr = BUF_WAVE_ADDR + (u32)(slot & 1) * 0x10000u;
    const u8 *head = iopRam + ramAddr;

    stopVoice();
    memset(&s_Voice, 0, sizeof(s_Voice));
    s_Voice.fromRam = 1;
    s_Voice.ramAddr = ramAddr;
    s_Voice.stereo = (rd32(head + 4) & 1u) != 0;
    s_Voice.totalSectors = rd32(head + 12);
    s_Voice.pitch = rd16(head + 16);
    if (s_Voice.pitch == 0 || s_Voice.pitch > 0x3FFF) {
        s_Voice.pitch = 4096;
    }
    s_Voice.vol = vol > 0 ? vol : 127;
    s_Voice.pan = pan >= 0 ? pan : 64;
    if (s_Voice.totalSectors > 0 && s_Voice.totalSectors <= 32) {
        s_Voice.standby = 1;
        s_Voice.active = loadNextVoiceSector(&s_Voice);
    }
}

static void voiceSample(s32 out[2])
{
    if (!s_Voice.active) {
        return;
    }
    if (s_Voice.mod) {
        s16 s[2] = { 0, 0 };
        if (ffxModAudioRead(s_Voice.mod, s, 1) == 0) {
            stopVoice();
            return;
        }
        s32 vl = (s32)s[0] * s_Voice.vol / 127;
        s32 vr = (s32)s[1] * s_Voice.vol / 127;
        int vpct = spuMixVoice();
        spuRecordSpeechPeak(vl, vr);
        if (vpct != 100) {
            vl = (vl * vpct) / 100;
            vr = (vr * vpct) / 100;
        }
        out[0] += vl;
        out[1] += vr;
        return;
    }
    {
        u32 idx = s_Voice.phaseFrac >> 12;
        if (idx >= s_Voice.totalSecSamples) {
            if (!loadNextVoiceSector(&s_Voice)) {
                s_Voice.active = 0;
                return;
            }
            idx = 0;
        }
        {
            s32 l = s_Voice.pcmL[idx];
            s32 r = s_Voice.pcmR[idx];
            int panL = s_Voice.pan <= 64 ? 64 : 128 - s_Voice.pan;
            int panR = s_Voice.pan >= 64 ? 64 : s_Voice.pan;

            s32 vl = (l * s_Voice.vol * panL) >> 13;
            s32 vr = (r * s_Voice.vol * panR) >> 13;
            int vpct = spuMixVoice();
            spuRecordSpeechPeak(vl, vr);
            if (vpct != 100) {
                vl = (vl * vpct) / 100;
                vr = (vr * vpct) / 100;
            }
            out[0] += vl;
            out[1] += vr;
        }
        s_Voice.phaseFrac += s_Voice.pitch;
        if ((s_Voice.phaseFrac >> 12) >= s_Voice.totalSecSamples) {
            if (!loadNextVoiceSector(&s_Voice)) {
                s_Voice.active = 0;
            }
        }
    }
}

/* ---- Movie Straight-PCM Streamer (0x38 / 0x33 / 0x3E / 0x40) ---- */

static struct {
    int active;
    u32 areaSize;   /* bytes for both halves combined, default 0xC800 */
    u32 halfIndex;  /* 0 or 1, reported in g_SqsIopStatus[4] */
    u32 frameInHalf;
    int vol;
} s_Straight;

static void straightSample(s32 out[2])
{
    u32 halfBytes, halfFrames, block, posInBlock, addr;
    s16 l, r;

    if (!s_Straight.active || s_Straight.areaSize < 2048) {
        return;
    }
    halfBytes = s_Straight.areaSize / 2;
    halfFrames = halfBytes / 4;
    if (s_Straight.frameInHalf >= halfFrames) {
        s_Straight.frameInHalf = 0;
        s_Straight.halfIndex ^= 1u;
    }
    /* Each 1024-byte block has 256 s16 Left samples followed by 256 s16 Right samples */
    block = s_Straight.frameInHalf / 256;
    posInBlock = s_Straight.frameInHalf % 256;
    addr = BUF_WAVE_ADDR + s_Straight.halfIndex * halfBytes + block * 1024 + posInBlock * 2;
    if (addr + 514 <= IOP_RAM) {
        l = (s16)rd16(iopRam + addr);
        r = (s16)rd16(iopRam + addr + 512);
        {
            s32 fl = (s32)l * s_Straight.vol / 127;
            s32 fr = (s32)r * s_Straight.vol / 127;
            int fpct = spuMixFmv();
            if (fpct != 100) {
                fl = (fl * fpct) / 100;
                fr = (fr * fpct) / 100;
            }
            out[0] += fl;
            out[1] += fr;
        }
    }
    s_Straight.frameInHalf++;
    if (s_Straight.frameInHalf >= halfFrames) {
        s_Straight.frameInHalf = 0;
        s_Straight.halfIndex ^= 1u;
    }
}

/* ---- Driver State, Status DMA, and RPC Command Dispatcher ---- */

static u32 s_StatusEeAddr;
static u32 s_StatusWords[16];
static u32 s_SampleCount;
static unsigned long long s_TotalSamples;
static unsigned long long s_TotalCommands;

static void updateEeStatus(void)
{
    s_StatusWords[0] = 0;
    s_StatusWords[3] = s_TickClock;
    s_StatusWords[4] = s_Straight.halfIndex;
    s_StatusWords[5] = 0;
    s_StatusWords[6] = s_Voice.active ? 1u : 0u;
    s_StatusWords[8] = s_TickClock;
    s_StatusWords[9] = s_TickClock;
    s_StatusWords[10] = s_TickClock;
    if (s_StatusEeAddr) {
        void *dst = ffxDmaAddress(s_StatusEeAddr);
        if (dst) {
            memcpy(dst, s_StatusWords, sizeof(s_StatusWords));
        }
    }
}

static void execPacketCommand(const u32 *w)
{
    u32 cmd = w[0];

    s_TotalCommands++;
    if (ffxOptions.traceSound && ffxVsyncCount >= ffxOptions.traceSound) {
        ffxLog("sound(native): command 0x%X: %X %X %X %X %X %X %X", cmd, w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
    switch (cmd) {
    case 0x00: /* SqsAllVoiceTerminate */
        stopBgmSlot(0);
        stopBgmSlot(1);
        stopSe(-1, -1);
        stopVoice();
        s_Straight.active = 0;
        spuKeyOff(0, 0x00FFFFFFu);
        spuKeyOff(1, 0x00FFFFFFu);
        break;
    case 0x07: /* SqsSetReverbEnable(on) */
        s_RevEnabled = w[1] != 0;
        spuApplyReverbPreset(0, s_RevEnabled ? 5 : 0, s_RevDepth[0]);
        spuApplyReverbPreset(1, s_RevEnabled ? 5 : 0, s_RevDepth[1]);
        break;
    case 0x09: /* SqsSoundMuteSet */
        if (w[2]) s_GlobalMuteFlags |= (int)w[1];
        else s_GlobalMuteFlags &= ~(int)w[1];
        break;
    case 0x0A: /* SqsSetReverb(core, mode, depth, delay, feedback) */
        if (w[1] < 2) {
            spuApplyReverbPreset((int)w[1], (int)w[2], (u16)w[3]);
        }
        break;
    case 0x0B: /* SqsSetReverbDepth(core, depth) */
        if (w[1] < 2) {
            u32 volBase = R_VOLUMES + w[1] * 0x28u;
            u16 d = s_RevEnabled ? (u16)w[2] : 0;
            s_RevDepth[w[1]] = (u16)w[2];
            spuWrite(volBase + 4u, d);
            spuWrite(volBase + 6u, d);
        }
        break;
    case 0x0C: /* SqsSetReverbPlaySwitch(on) */
        s_RevEnabled = w[1] != 0;
        spuApplyReverbPreset(0, s_RevEnabled ? 5 : 0, s_RevDepth[0]);
        spuApplyReverbPreset(1, s_RevEnabled ? 5 : 0, s_RevDepth[1]);
        break;
    case 0x0D: /* SqsWaveFree */
        {
            WaveBank *b = findBankById((int)w[1]);
            if (b) freeBank(b);
        }
        break;
    case 0x0E: /* SqsWaveSlotFreeAll */
        for (int i = 0; i < MAX_WAVE_BANKS; i++) {
            if (s_Banks[i].used && s_Banks[i].slot > 0) {
                freeBank(&s_Banks[i]);
            }
        }
        break;
    case 0x0F: /* SqsWaveSlotLoad(slot, waveId) */
        loadWaveFromDisc((int)w[1], (int)w[2]);
        break;
    case 0x11: /* SqsBattleWaveDataSend */
        {
            const u8 *p = iopRam + BUF_WAVE_ADDR;
            int waveId = (rd16(p) == 0x4457) ? (int)rd16(p + 2) : -2;
            loadWaveFromMemory(-1, waveId, p, 0x31000);
        }
        break;
    case 0x12: /* iMusicStop */
        stopBgmSlot(0);
        break;
    case 0x13: /* iMusicClear */
        stopBgmSlot(0);
        stopBgmSlot(1);
        break;
    case 0x14: /* SqsMusicDataSend */
        {
            u32 sz = rd32(iopRam + BUF_MUSIC_ADDR + 16);
            if (sz >= 36 && sz <= 0x10000) {
                free(s_StagedBgmData);
                s_StagedBgmData = malloc(sz);
                if (s_StagedBgmData) {
                    memcpy(s_StagedBgmData, iopRam + BUF_MUSIC_ADDR, sz);
                    s_StagedBgmSize = sz;
                    s_StagedBgmId = (s16)rd16(s_StagedBgmData + 4);
                }
            }
        }
        break;
    case 0x15: /* SqsMusicLoad(bgmId) */
        loadBgmById((int)w[1]);
        break;
    case 0x16: /* iMusicStart(bgmId) */
    case 0x17: /* iMusicPhrasePlay(bgmId, phrase) */
    case 0x18: /* iMusicPlayFast(bgmId) */
    case 0x19: /* iMusicCrossPlay(bgmId, time) */
        playBgmById((int)w[1]);
        break;
    case 0x22: /* iMusicMuteSet(bgmId, mute) */
        if (s_Bgm[0].active) {
            s_Bgm[0].muted = w[2] != 0 || s_ModBgm != NULL;
        }
        break;
    case 0x24: /* iMusicVolumeFadeOut(bgmId, time) */
        if (s_Bgm[0].active) {
            int cnt = (int)w[2];
            if (cnt > 0) {
                s_Bgm[0].masterVolCnt = cnt;
                s_Bgm[0].masterVolStep = -s_Bgm[0].masterVol / cnt;
                s_Bgm[0].fadeOutStop = 1;
            } else {
                stopBgmSlot(0);
            }
        }
        break;
    case 0x1C: /* Music volume direct */
        if (s_Bgm[0].active) {
            s_Bgm[0].masterVol = (s32)(w[2] & 0x7Fu) << 12;
            s_Bgm[0].masterVolCnt = 0;
            s_Bgm[0].fadeOutStop = 0;
        }
        break;
    case 0x1D: /* Music volume fade */
        if (s_Bgm[0].active) {
            int cnt = (int)w[2];
            s32 target = (s32)(w[3] & 0x7Fu) << 12;
            s_Bgm[0].fadeOutStop = 0;
            if (cnt > 0) {
                s_Bgm[0].masterVolCnt = cnt;
                s_Bgm[0].masterVolStep = (target - s_Bgm[0].masterVol) / cnt;
            } else {
                s_Bgm[0].masterVol = target;
                s_Bgm[0].masterVolCnt = 0;
            }
        }
        break;
    case 0x25: /* SqsSeStop(type, seId) */
        stopSe((int)w[1], (int)w[2]);
        break;
    case 0x26: /* SqsSeBlockDataSend */
        {
            u32 sz = rd32(iopRam + BUF_MUSIC_ADDR + 12);
            if (sz > 0 && sz <= 0x10000) {
                stopSe(0, -1);
                free(s_SebData);
                s_SebData = malloc(sz);
                if (s_SebData) {
                    memcpy(s_SebData, iopRam + BUF_MUSIC_ADDR, sz);
                    s_SebSize = sz;
                }
            }
        }
        break;
    case 0x27: /* SqsSeSeparateDataSend(size, loadWaves) */
        if (w[1] > 0 && w[1] <= 0x10000) {
            const u8 *buf = iopRam + BUF_MUSIC_ADDR;
            u32 total = w[1];
            int loadWaves = (int)w[2];
            u32 off = 0;

            while (off + 24 <= total) {
                if (memcmp(buf + off, "SeSep   ", 8) != 0) {
                    off += 4;
                    continue;
                }
                {
                    int sepId = (int)rd32(buf + off + 8);
                    u32 sepSize = rd32(buf + off + 12);
                    SepEntry *slot = NULL;

                    if (sepSize < 24 || off + sepSize > total) {
                        sepSize = total - off;
                    }
                    for (int i = 0; i < MAX_SEP_SLOTS; i++) {
                        if (s_Seps[i].used && s_Seps[i].id == sepId) { slot = &s_Seps[i]; break; }
                    }
                    if (!slot) {
                        for (int i = 0; i < MAX_SEP_SLOTS; i++) {
                            if (!s_Seps[i].used) { slot = &s_Seps[i]; break; }
                        }
                    }
                    if (slot) {
                        free(slot->data);
                        slot->data = malloc(sepSize);
                        if (slot->data) {
                            memcpy(slot->data, buf + off, sepSize);
                            slot->size = sepSize;
                            slot->id = sepId;
                            slot->used = 1;
                        }
                    }
                    if (loadWaves && sepSize >= 21) {
                        u16 waveId = rd16(buf + off + 17);
                        if (waveId != 0 && !findBankById((int)waveId)) {
                            loadWaveFromDisc(-1, (int)waveId);
                        }
                    }
                    off += (sepSize + 3u) & ~3u;
                }
            }
        }
        break;
    case 0x28: /* SqsSeBlockWaveLoad(seIdx, flag) */
        /* Resident SE wave slots (0, 1, 2) are loaded via 0x0F (SqsWaveSlotLoad);
         * ensure slot 0 is present without loading unrelated BGM wave banks. */
        if (!findBankBySlot(0)) {
            loadWaveFromDisc(0, 0);
        }
        break;
    case 0x29: /* SqsSePlay(type, handle, seId, pan, vol) */
    case 0x2A: /* SqsSeTimePlay(type, handle, seId, pan, vol, time) */
        startSe((int)w[1], (int)w[2], (int)w[3], (int)(w[4] & 0x7Fu), (int)(w[5] & 0x7Fu));
        break;
    case 0x2B: /* SqsSeVolumeDirect(type, seId, vol) */
        for (int i = 0; i < MAX_SE_TRACKS; i++) {
            SeqTrack *t = &s_SeTracks[i];
            if (t->active && t->seType == (int)w[1] && (t->seId == (int)w[2] || t->seHandle == (int)w[2])) {
                t->seMasterVol = (s32)(w[3] & 0x7Fu) << 12;
                t->seMasterVolCnt = 0;
                t->seFadeOutStop = 0;
                updateTrackVoicesVol(t, t->seMasterVol >> 12, (s_GlobalMuteFlags & 2) != 0);
            }
        }
        break;
    case 0x2C: /* SqsSeVolumeTranslate(type, seId, time, vol) */
        for (int i = 0; i < MAX_SE_TRACKS; i++) {
            SeqTrack *t = &s_SeTracks[i];
            if (t->active && t->seType == (int)w[1] && (t->seId == (int)w[2] || t->seHandle == (int)w[2])) {
                int cnt = (int)w[3];
                s32 target = (s32)(w[4] & 0x7Fu) << 12;
                t->seFadeOutStop = 0;
                if (cnt > 0) {
                    t->seMasterVolCnt = cnt;
                    t->seMasterVolStep = (target - t->seMasterVol) / cnt;
                } else {
                    t->seMasterVol = target;
                    t->seMasterVolCnt = 0;
                    updateTrackVoicesVol(t, t->seMasterVol >> 12, (s_GlobalMuteFlags & 2) != 0);
                }
            }
        }
        break;
    case 0x2D: /* SqsSePanDirect(type, seId, pan) */
        for (int i = 0; i < MAX_SE_TRACKS; i++) {
            SeqTrack *t = &s_SeTracks[i];
            if (t->active && t->seType == (int)w[1] && (t->seId == (int)w[2] || t->seHandle == (int)w[2])) {
                t->pan = (s32)(w[3] & 0x7Fu) << 12;
                t->panCnt = 0;
                updateTrackVoicesVol(t, t->seMasterVol >> 12, (s_GlobalMuteFlags & 2) != 0);
            }
        }
        break;
    case 0x31: /* SqsSeVolumeFadeOut(type, seId, time) */
        for (int i = 0; i < MAX_SE_TRACKS; i++) {
            SeqTrack *t = &s_SeTracks[i];
            if (t->active && t->seType == (int)w[1] && (t->seId == (int)w[2] || t->seHandle == (int)w[2])) {
                int cnt = (int)w[3];
                if (cnt > 0) {
                    t->seMasterVolCnt = cnt;
                    t->seMasterVolStep = -t->seMasterVol / cnt;
                    t->seFadeOutStop = 1;
                } else {
                    releaseTrackVoices(t);
                    t->active = 0;
                }
            }
        }
        break;
    case 0x32: /* iVoiceStop */
        stopVoice();
        break;
    case 0x33: /* SqsStraightStreamingStop */
        s_Straight.active = 0;
        if (w[1] == 0) {
            s_Straight.halfIndex = 0;
            s_Straight.frameInHalf = 0;
        }
        break;
    case 0x34: /* iVoiceStandby(name, sector, ...) */
        voiceStandbySector(w[1]);
        break;
    case 0x35: /* iVoiceStart(pan, vol) */
        if (s_Voice.standby) {
            s_Voice.pan = (int)(w[1] & 0x7Fu);
            s_Voice.vol = (int)(w[2] & 0x7Fu);
            if (s_Voice.mod) {
                s_Voice.active = 1;
            } else {
                s_Voice.active = loadNextVoiceSector(&s_Voice);
            }
        }
        break;
    case 0x36: /* SqsBattleStreamingStart(slot, pan, vol) */
        voiceStartRam((int)(w[1] & 1u), (int)(w[3] & 0x7Fu), (int)(w[2] & 0x7Fu));
        break;
    case 0x38: /* SqsStraightStreamingStart */
        s_Straight.active = 1;
        s_Straight.halfIndex = 0;
        s_Straight.frameInHalf = 0;
        if (s_Straight.vol == 0) s_Straight.vol = 127;
        break;
    case 0x3A: /* iVoiceVolumeDirect */
        s_Voice.vol = (int)(w[1] & 0x7Fu);
        break;
    case 0x3B: /* iVoiceVolumeTranslate */
        s_Voice.vol = (int)(w[2] & 0x7Fu);
        break;
    case 0x3C: /* iVoicePanDirect */
        s_Voice.pan = (int)(w[1] & 0x7Fu);
        break;
    case 0x3D: /* iVoicePanTranslate */
        s_Voice.pan = (int)(w[2] & 0x7Fu);
        break;
    case 0x3E: /* SqsStraightStreamingVolumeDirect */
        s_Straight.vol = (int)(w[1] & 0x7Fu);
        break;
    case 0x3F: /* SqsStraightStreamingVolumeTranslate */
        s_Straight.vol = (int)(w[2] & 0x7Fu);
        break;
    case 0x40: /* SqsSetStraightStreamAreaSize */
        if (w[1] >= 2048 && w[1] <= 0x20000) {
            s_Straight.areaSize = w[1];
        }
        break;
    default:
        break;
    }
}

/* ---- Public Interface (iop.h) ---- */

static u32 s_SeTickDiv;

int nativeBoot(void)
{
    spuInitNative();
    memset(s_Banks, 0, sizeof(s_Banks));
    memset(s_Bgm, 0, sizeof(s_Bgm));
    memset(s_SeTracks, 0, sizeof(s_SeTracks));
    memset(s_Seps, 0, sizeof(s_Seps));
    memset(s_VoicePool, 0, sizeof(s_VoicePool));
    memset(&s_Voice, 0, sizeof(s_Voice));
    memset(&s_Straight, 0, sizeof(s_Straight));
    s_Straight.areaSize = 0xC800;
    s_Straight.vol = 127;
    s_SpuCursor = SPU_MEM_START;
    s_SpuDynamicBase = SPU_MEM_START;
    s_VoiceAgeCounter = 0;
    s_SeTickDiv = 0;
    s_StatusEeAddr = 0;
    s_SampleCount = 0;
    s_TickClock = 0;
    s_TotalSamples = 0;
    s_TotalCommands = 0;
    s_GlobalMuteFlags = 0;
    return 0;
}

static void sequencerTick(void)
{
    s_TickClock++;
    for (int s = 0; s < MAX_BGM_SLOTS; s++) {
        BgmSeq *b = &s_Bgm[s];
        int anyActive = 0;
        int volDirty = 0;

        if (!b->active) {
            continue;
        }
        if (b->masterVolCnt > 0) {
            b->masterVol += b->masterVolStep;
            if (b->masterVol < 0) b->masterVol = 0;
            if (b->masterVol > (127 << 12)) b->masterVol = 127 << 12;
            b->masterVolCnt--;
            volDirty = 1;
            if (b->masterVolCnt == 0 && b->fadeOutStop) {
                stopBgmSlot(s);
                continue;
            }
        }
        /* Exact tick rate: (tempo BPM * ppqn) / 60 ticks/sec, stepped at 240 Hz */
        b->tempoAcc += (s64)b->tempo * (s64)(b->ppqn ? b->ppqn : 48);
        while (b->tempoAcc >= ((s64)(240 * 60) << 12)) {
            b->tempoAcc -= ((s64)(240 * 60) << 12);
            for (int i = 0; i < b->numTracks; i++) {
                tickTrack(b, &b->tracks[i], b->masterVol >> 12, b->muted || (s_GlobalMuteFlags & 1), volDirty);
            }
            volDirty = 0;
        }
        if (volDirty) {
            for (int i = 0; i < b->numTracks; i++) {
                SeqTrack *t = &b->tracks[i];
                if (t->active) {
                    updateTrackVoicesVol(t, b->masterVol >> 12, b->muted || (s_GlobalMuteFlags & 1));
                }
            }
        }
        for (int i = 0; i < b->numTracks; i++) {
            if (b->tracks[i].active) {
                anyActive = 1;
                break;
            }
        }
        if (!anyActive && !(s == 0 && s_ModBgm)) {
            stopBgmSlot(s);
        }
    }
    /* SE tracks run at 80 Hz (every 3rd 240 Hz tick = 600 samples/tick, matching IOPSOUND.IRX) */
    if (++s_SeTickDiv >= 3) {
        s_SeTickDiv = 0;
        for (int i = 0; i < MAX_SE_TRACKS; i++) {
            SeqTrack *t = &s_SeTracks[i];
            int seVolDirty = 0;

            if (!t->active) {
                continue;
            }
            if (t->seMasterVolCnt > 0) {
                t->seMasterVol += t->seMasterVolStep;
                if (t->seMasterVol < 0) t->seMasterVol = 0;
                if (t->seMasterVol > (127 << 12)) t->seMasterVol = 127 << 12;
                t->seMasterVolCnt--;
                seVolDirty = 1;
                if (t->seMasterVolCnt == 0 && t->seFadeOutStop) {
                    releaseTrackVoices(t);
                    t->active = 0;
                    continue;
                }
            }
            tickTrack(NULL, t, t->seMasterVol >> 12, (s_GlobalMuteFlags & 2) != 0, seVolDirty);
        }
    }
    updateEeStatus();
}

void nativeStep(s16 out[2])
{
    s16 spu[2];
    s32 mix[2];

    if (++s_SampleCount >= SEQ_TICK_SAMPLES) {
        s_SampleCount = 0;
        sequencerTick();
    }
    spuSample(spu);
    mix[0] = spu[0];
    mix[1] = spu[1];

    /* Mix custom modded BGM if active */
    if (s_ModBgm && !(s_GlobalMuteFlags & 1)) {
        s16 modS[2] = { 0, 0 };
        if (ffxModAudioRead(s_ModBgm, modS, 1) > 0) {
            int vol = s_Bgm[0].active ? (s_Bgm[0].masterVol >> 12) : 127;
            s32 ml = (s32)modS[0] * vol / 127;
            s32 mr = (s32)modS[1] * vol / 127;
            int mpct = spuMixMusic();
            if (mpct != 100) {
                ml = (ml * mpct) / 100;
                mr = (mr * mpct) / 100;
            }
            mix[0] += ml;
            mix[1] += mr;
        }
    }
    /* Mix VS voice / battle stream */
    voiceSample(mix);
    /* Mix movie straight-PCM stream */
    straightSample(mix);

    out[0] = (s16)clamp16(mix[0]);
    out[1] = (s16)clamp16(mix[1]);
    s_TotalSamples++;
}

int nativeCall(u32 server, int command, const void *send, int sendSize, void *receive, int receiveSize)
{
    const u32 *in = (const u32 *)send;
    u32 *out = (u32 *)receive;

    if (server == 0x1001) {
        /* Standby completion server: echo sequence number send[1] back in receive[0] */
        if (out && receiveSize >= 4) {
            out[0] = (in && sendSize >= 8) ? in[1] : 0;
        }
        updateEeStatus();
        return 0;
    }
    if (server != 0x1000) {
        return -1;
    }
    if (command == 0) {
        /* Packet queue: 32-byte commands (except 0xE = 64 bytes, 0x34 = 128 bytes) */
        for (int off = 0; off + 32 <= sendSize;) {
            const u32 *pkt = (const u32 *)((const u8 *)send + off);
            u32 cmd = pkt[0];

            execPacketCommand(pkt);
            if (cmd == 0x34) {
                off += 128;
            } else if (cmd == 0x0E) {
                off += 64;
            } else {
                off += 32;
            }
        }
        if (out && receiveSize >= 56) {
            out[0] = 0;
            out[4] = (s_Bgm[0].active ? 1u : 0u) | (s_Bgm[1].active ? 2u : 0u);
            out[6] = 0;
            out[12] = 0;
            out[13] = s_Voice.active ? 1u : 0u;
        }
        updateEeStatus();
        return 0;
    }
    switch (command) {
    case 1: /* SqsInitIop */
        if (sendSize >= 8) {
            s_StatusEeAddr = in[1];
        }
        if (out && receiveSize >= 20) {
            out[0] = BUF_MUSIC_ADDR;
            out[1] = BUF_WAVE_INFO_ADDR;
            out[2] = BUF_MUSIC_INFO_ADDR;
            out[3] = BUF_WAVE_ADDR;
            out[4] = BUF_SHOUT_ADDR;
        }
        updateEeStatus();
        break;
    case 4: /* SqsInitWaveInfo */
        if (sendSize >= 4) {
            s_WaveBaseSector = in[0];
        }
        break;
    case 5: /* SqsInitMusicInfo */
        if (sendSize >= 4) {
            s_MusicBaseSector = in[0];
        }
        break;
    case 8: /* iMusicPlayStatus */
        if (out && receiveSize >= 4) {
            out[0] = (s_Bgm[0].active ? 1u : 0u) | (s_Bgm[1].active ? 2u : 0u);
        }
        break;
    case 9: /* SqsSeSeparateClear */
        if (sendSize >= 4) {
            int id = (int)in[0];
            for (int i = 0; i < MAX_SEP_SLOTS; i++) {
                if (s_Seps[i].used && (id < 0 || s_Seps[i].id == id)) {
                    free(s_Seps[i].data);
                    memset(&s_Seps[i], 0, sizeof(s_Seps[i]));
                }
            }
        }
        break;
    case 0xA: /* SqsSeSeparateMaskClear */
        if (sendSize >= 32) {
            for (int i = 0; i < MAX_SEP_SLOTS; i++) {
                if (!s_Seps[i].used) continue;
                int keep = 0;
                for (int k = 0; k < 8; k++) {
                    if ((int)in[k] == s_Seps[i].id) { keep = 1; break; }
                }
                if (!keep) {
                    free(s_Seps[i].data);
                    memset(&s_Seps[i], 0, sizeof(s_Seps[i]));
                }
            }
        }
        break;
    case 0x19: /* SqsWaveGetSpuAddr */
        if (out && receiveSize >= 4 && sendSize >= 4) {
            WaveBank *b = findBankById((int)in[0]);
            out[0] = b ? b->spuAddr : 0;
        }
        break;
    default:
        if (out && receiveSize >= 4) {
            out[0] = 0;
        }
        break;
    }
    updateEeStatus();
    return 0;
}

int nativeDone(u32 server)
{
    (void)server;
    return 1;
}

void nativeReport(void)
{
    ffxLog("sound(native): generated %llu samples, processed %llu commands (0 MIPS instructions)",
           s_TotalSamples, s_TotalCommands);
    stopBgmSlot(0);
    stopBgmSlot(1);
    stopVoice();
    for (int i = 0; i < MAX_WAVE_BANKS; i++) {
        freeBank(&s_Banks[i]);
    }
    free(s_SebData);
    s_SebData = NULL;
    free(s_StagedBgmData);
    s_StagedBgmData = NULL;
    for (int i = 0; i < MAX_SEP_SLOTS; i++) {
        free(s_Seps[i].data);
        s_Seps[i].data = NULL;
    }
}
