/* Unit tests for the unified mod loader (mods/textures/, mods/audio/, mods/disc/). */
#define _POSIX_C_SOURCE 200112L
#include "mods.h"
#include "texture.h"
#include "file_source.h"
#include "gs.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

void ffxFatal(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    exit(1);
}

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "tests/mods.c:%d: FAILED: %s\n", __LINE__, #cond); return 1; } } while (0)

static void putLe16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void putLe32(u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static int writeTestWav(const char *path, u32 sampleRate, u16 channels, const s16 *samples, u32 frames, int withLoop, u32 loopStart, u32 loopEnd)
{
    u32 dataBytes = frames * channels * 2;
    u32 smplBytes = withLoop ? 60 : 0;
    u32 riffSize = 4 + 24 + 8 + dataBytes + (withLoop ? 8 + smplBytes : 0);
    u8 hdr[44];
    FILE *f = fopen(path, "wb");

    if (!f) {
        return -1;
    }
    memcpy(hdr + 0, "RIFF", 4);
    putLe32(hdr + 4, riffSize);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    putLe32(hdr + 16, 16);
    putLe16(hdr + 20, 1);
    putLe16(hdr + 22, channels);
    putLe32(hdr + 24, sampleRate);
    putLe32(hdr + 28, sampleRate * channels * 2);
    putLe16(hdr + 32, (u16)(channels * 2));
    putLe16(hdr + 34, 16);
    memcpy(hdr + 36, "data", 4);
    putLe32(hdr + 40, dataBytes);
    fwrite(hdr, 1, sizeof(hdr), f);
    fwrite(samples, 2, (size_t)frames * channels, f);
    if (withLoop) {
        u8 smpl[68] = { 0 };
        memcpy(smpl + 0, "smpl", 4);
        putLe32(smpl + 4, 60);
        putLe32(smpl + 8 + 28, 1); /* 1 loop */
        putLe32(smpl + 8 + 36 + 8, loopStart);
        putLe32(smpl + 8 + 36 + 12, loopEnd);
        fwrite(smpl, 1, sizeof(smpl), f);
    }
    fclose(f);
    return 0;
}

int main(void)
{
    char root[512], p[1024];
    u32 pixels256[256 * 256];
    u32 pixels128[128 * 128];

    snprintf(root, sizeof(root), "test_mods_tmp");
    MKDIR(root);
    snprintf(p, sizeof(p), "%s/textures", root); MKDIR(p);
    snprintf(p, sizeof(p), "%s/textures/12", root); MKDIR(p);
    snprintf(p, sizeof(p), "%s/audio", root); MKDIR(p);
    snprintf(p, sizeof(p), "%s/disc", root); MKDIR(p);
    snprintf(p, sizeof(p), "%s/disc/DATA", root); MKDIR(p);

    /* 1. Prepare HD texture replacements (both naming styles) */
    for (u32 i = 0; i < 256 * 256; i++) {
        pixels256[i] = 0xFF336699u; /* R=0x99, G=0x66, B=0x33 */
    }
    for (u32 i = 0; i < 128 * 128; i++) {
        pixels128[i] = 0xFF112233u; /* R=0x33, G=0x22, B=0x11 */
    }
    snprintf(p, sizeof(p), "%s/textures/12_2178_28544.png", root);
    CHECK(pngWritePixels(p, pixels256, 256, 256, 256) == 0);
    snprintf(p, sizeof(p), "%s/textures/12/2179@4096.png", root);
    CHECK(pngWritePixels(p, pixels128, 128, 128, 128) == 0);

    /* 2. Prepare audio replacements (BGM WAV with smpl loop + sector mono WAV) */
    {
        s16 bgm[16 * 2];
        s16 voice[8];
        for (int i = 0; i < 16; i++) {
            bgm[i * 2 + 0] = (s16)(1000 + i * 100);
            bgm[i * 2 + 1] = (s16)(-1000 - i * 100);
        }
        for (int i = 0; i < 8; i++) {
            voice[i] = (s16)(500 * (i + 1));
        }
        snprintf(p, sizeof(p), "%s/audio/bgm_42.wav", root);
        CHECK(writeTestWav(p, 48000, 2, bgm, 16, 1, 4, 12) == 0);
        snprintf(p, sizeof(p), "%s/audio/sector_19C4.wav", root);
        CHECK(writeTestWav(p, 48000, 1, voice, 8, 0, 0, 0) == 0);
    }

    /* 3. Prepare disc file replacements (named file + raw sector patch) */
    {
        u8 data[3000];
        FILE *f;
        for (u32 i = 0; i < sizeof(data); i++) {
            data[i] = (u8)((i * 7 + 13) & 0xFF);
        }
        snprintf(p, sizeof(p), "%s/disc/DATA/TEST.BIN", root);
        f = fopen(p, "wb");
        CHECK(f != NULL);
        CHECK(fwrite(data, 1, sizeof(data), f) == sizeof(data));
        fclose(f);

        snprintf(p, sizeof(p), "%s/disc/sector_ABCD.bin", root);
        f = fopen(p, "wb");
        CHECK(f != NULL);
        CHECK(fwrite(data, 1, 2048, f) == 2048);
        fclose(f);
    }

    /* Initialize mod loader pointing at our test root */
    ffxModsInit(root, NULL);
    CHECK(ffxModsEnabled() == 1);
    CHECK(strcmp(ffxModsDir(), root) == 0);

    /* Test A: Texture mod resolution + integration with textureImage() */
    {
        FfxFileSource s1 = { 12, 2178, 28544 };
        FfxFileSource s2 = { 12, 2179, 4096 };
        FfxFileSource sMiss = { 12, 9999, 0 };
        const FfxModTexture *t1 = ffxModTextureFind(&s1);
        const FfxModTexture *t2 = ffxModTextureFind(&s2);

        CHECK(t1 != NULL && t1->width == 256 && t1->height == 256);
        CHECK(t1->rgba[0] == 0x99 && t1->rgba[1] == 0x66 && t1->rgba[2] == 0x33 && t1->rgba[3] == 0xFF);
        CHECK(t2 != NULL && t2->width == 128 && t2->height == 128);
        CHECK(t2->rgba[0] == 0x33 && t2->rgba[1] == 0x22 && t2->rgba[2] == 0x11 && t2->rgba[3] == 0xFF);
        CHECK(ffxModTextureFind(&sMiss) == NULL);

        /* Verify textureImage + textureBind + textureBound + textureTile attach HD replacement */
        static u8 fakeFile[40000];
        memset(fakeFile, 0x55, sizeof(fakeFile));
        ffxFileLoaded(fakeFile, sizeof(fakeFile), 12, 2178);
        Texture *img = textureImage(fakeFile + 28544, 64, 32, PSMCT32, 1, 8192);
        CHECK(img != NULL);
        CHECK(img->width == 64 && img->height == 32);
        CHECK(img->hdWidth == 256 && img->hdHeight == 256 && img->hdPixels == t1->rgba);

        /* Bind to GS memory and verify textureBound() + textureTile() expose HD metadata & RGBA8888 words */
        textureBind(img, 64, fakeFile + 28544);
        GsState gs = { .tbp0 = 64, .tbw0 = 1, .tw = 6, .th = 5, .tpsm = PSMCT32 };
        const Texture *bound = textureBound(&gs);
        CHECK(bound == img);
        CHECK(bound->hdPixels == t1->rgba && bound->hdWidth == 256 && bound->hdHeight == 256);
        u32 firstWord = 0;
        memcpy(&firstWord, bound->hdPixels, 4);
        CHECK(firstWord == 0xFF336699u);
        gs.hdImage = 1;
        gs.hdWidth = bound->hdWidth;
        gs.hdHeight = bound->hdHeight;
        CHECK(gs.hdImage == 1 && gs.hdWidth == 256 && gs.hdHeight == 256);

        const Texture *tile = textureTile(64, PSMCT32);
        CHECK(tile != NULL && tile->hdPixels == t1->rgba && tile->hdWidth == 256 && tile->hdHeight == 256);

        textureClear();
        ffxFilesForget(fakeFile, sizeof(fakeFile));
    }

    /* Test B: Audio mod resolution (BGM looping with smpl points + one-shot sector voice) */
    {
        FfxModAudioStream *bgm = ffxModAudioOpen(42, 0, 1);
        s16 out[20 * 2];

        CHECK(bgm != NULL);
        CHECK(ffxModAudioRead(bgm, out, 20) == 20);
        CHECK(!ffxModAudioEnded(bgm));
        /* Frames 0..11 are 1000..2100; frame 12 wraps to loopStart=4 (1400)! */
        CHECK(out[0 * 2 + 0] == 1000 && out[0 * 2 + 1] == -1000);
        CHECK(out[11 * 2 + 0] == 2100 && out[11 * 2 + 1] == -2100);
        CHECK(out[12 * 2 + 0] == 1400 && out[12 * 2 + 1] == -1400);
        ffxModAudioClose(bgm);

        FfxModAudioStream *voice = ffxModAudioOpen(-1, 0x19C4, 0);
        CHECK(voice != NULL);
        CHECK(ffxModAudioRead(voice, out, 20) == 8);
        CHECK(ffxModAudioEnded(voice));
        CHECK(out[0 * 2 + 0] == 500 && out[0 * 2 + 1] == 500);
        CHECK(out[7 * 2 + 0] == 4000 && out[7 * 2 + 1] == 4000);
        ffxModAudioClose(voice);

        CHECK(ffxModAudioOpen(999, 0xDEAD, 0) == NULL);
    }

    /* Test C: Disc file & sector mod resolution */
    {
        char hostPath[1024];
        u32 sz = 0, virt;
        u8 sectorBuf[4096];

        CHECK(ffxModDiscFind("cdrom0:\\DATA\\TEST.BIN;1", hostPath, sizeof(hostPath), &sz) == 0);
        CHECK(sz == 3000);
        CHECK(ffxModDiscFind("cdrom0:\\DATA\\MISSING.BIN;1", hostPath, sizeof(hostPath), &sz) != 0);

        virt = ffxModDiscVirtualSector("cdrom0:\\DATA\\TEST.BIN;1", &sz);
        CHECK(virt >= 0x10000000u && sz == 3000);
        CHECK(ffxModDiscReadSectors(virt, 2, sectorBuf) == 1);
        CHECK(sectorBuf[0] == 13 && sectorBuf[1] == 20 && sectorBuf[2999] == (u8)((2999 * 7 + 13) & 0xFF));
        CHECK(sectorBuf[3000] == 0); /* zero-padded remainder of last sector */

        memset(sectorBuf, 0, sizeof(sectorBuf));
        CHECK(ffxModDiscReadSectors(0xABCD, 1, sectorBuf) == 1);
        CHECK(sectorBuf[0] == 13 && sectorBuf[2047] == (u8)((2047 * 7 + 13) & 0xFF));
        CHECK(ffxModDiscReadSectors(0x1234, 1, sectorBuf) == 0); /* unmodded -> fall back to ISO */
    }

    /* Test D: Texture dump -> reload round-trip */
    {
        char dumpDir[1024];
        u32 pixels[4] = { 0x80112233u, 0xFF445566u, 0x00778899u, 0x40AABBCCu };
        FfxFileSource src = { 7, 42, 128 };
        const FfxModTexture *reloaded;
        u32 got[4];

        snprintf(dumpDir, sizeof(dumpDir), "%s_dump", root);
        ffxModTextureDumpInit(dumpDir);
        CHECK(ffxModTextureDumpEnabled() == 1);
        ffxModTextureDump(&src, pixels, 2, 2);
        ffxModTextureDump(&src, pixels, 2, 2); /* dedup second call */

        ffxModsInit(dumpDir, NULL);
        CHECK(ffxModsEnabled() == 1);
        reloaded = ffxModTextureFind(&src);
        CHECK(reloaded != NULL && reloaded->width == 2 && reloaded->height == 2);
        memcpy(got, reloaded->rgba, sizeof(got));
        CHECK(got[0] == pixels[0] && got[1] == pixels[1] && got[2] == pixels[2] && got[3] == pixels[3]);
    }

    ffxModsShutdown();
    CHECK(ffxModsEnabled() == 0);
    return 0;
}
