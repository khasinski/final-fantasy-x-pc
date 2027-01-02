#ifndef FFX_MODS_H
#define FFX_MODS_H

/* Unified Mod Loader (mods/): texture, audio, and disc file replacements.
 * Directory selection order: --mods PATH > FFX_MODS > <binary_dir>/mods > <user_prefs>/mods. */
#include "common.h"
#include "ffx/types.h"
#include "file_source.h"
#include <stddef.h>

/* Lifecycle */
void ffxModsInit(const char *explicitPath, const char *argv0);
void ffxModsShutdown(void);
const char *ffxModsDir(void);
int ffxModsEnabled(void);

/* ---- Texture mods (mods/textures/) ---- */
typedef struct FfxModTexture {
    u32 width, height;
    u8 *rgba; /* width * height * 4 bytes (RGBA8888), owned by mod cache */
} FfxModTexture;

/* Looks up a replacement PNG for `source` in mods/textures/:
 *   mods/textures/<group>_<file>_<offset>.png
 *   mods/textures/<group>/<file>@<offset>.png
 *   (or exe_<offset>.png / exe/<offset>.png for FFX_FILE_EXECUTABLE)
 * Returns cached decoded RGBA texture at arbitrary HD resolution, or NULL if unmodded. */
const FfxModTexture *ffxModTextureFind(const FfxFileSource *source);

/* Texture dumping (--dump-textures DIR): exports decoded RGBA PNGs using the exact
 * filename convention expected by ffxModTextureFind() so modders can edit and drop
 * them straight into --mods. */
void ffxModTextureDumpInit(const char *dir);
int ffxModTextureDumpEnabled(void);
void ffxModTextureDump(const FfxFileSource *source, const u32 *rgba, u32 width, u32 height);
void ffxModTextureDumpReport(void);

/* ---- Audio mods (mods/audio/) ---- */
typedef struct FfxModAudioStream FfxModAudioStream;

/* Opens a replacement WAV (PCM16 mono/stereo, any rate, with optional smpl loop points) or raw 48kHz S16LE PCM
 * from mods/audio/ for a BGM track ID (bgmId >= 0) and/or disc sector (sector != 0).
 * If `loop` is nonzero, loops seamlessly (using WAV smpl loop points if present, otherwise full-track). */
FfxModAudioStream *ffxModAudioOpen(int bgmId, u32 sector, int loop);
/* Reads up to `frames` stereo 48kHz S16 frames into `out`. Returns frames produced (< frames on EOF). */
u32 ffxModAudioRead(FfxModAudioStream *stream, s16 *out, u32 frames);
int ffxModAudioEnded(const FfxModAudioStream *stream);
void ffxModAudioClose(FfxModAudioStream *stream);

/* ---- Disc file mods (mods/disc/) ---- */
/* Looks up a cdrom0: path in mods/disc/ (case-insensitive, version suffix ';1' stripped).
 * Returns 0 on hit and writes host path to `outPath` and byte size to `outSize`. */
int ffxModDiscFind(const char *discPath, char *outPath, size_t outPathSize, u32 *outSize);
/* Registers a virtual sector range (>= 0x10000000) for a modded disc file so sceCdSearchFile + sceCdRead
 * can stream it transparently. Returns virtual start sector, or 0 if not modded. */
u32 ffxModDiscVirtualSector(const char *discPath, u32 *outSize);
/* Reads `count` 2048-byte sectors from a virtual modded file or mods/disc/sector_<hex>.bin.
 * Returns 1 if handled (modded), 0 if unmodded (fall back to ISO), -1 on I/O error. */
int ffxModDiscReadSectors(u32 sector, u32 count, void *buffer);

#endif
