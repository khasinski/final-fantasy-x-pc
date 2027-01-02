/* tu_019 0x1132b8-0x113938: low; ~Ch (config/tu_map.tsv) */
/* Reads character data files through the CD library. At start it loads seven tables that list the ids of each kind of
 * character, and later finds the file of an id in them. It queues reads of character data and motion groups and
 * records them in the character cache, where a callback marks them as ready. Motion groups of the current event are
 * handed to the motion list in ch_seq.c when they arrive. */
#include "common.h"
#include "ffx_features.h"
#ifndef CH_ROM_TRACE
#define CH_ROM_TRACE(index, mem) ((void)0)
#endif
#include "ffx/chr_cmd.h"
#define Ch_RomReadEventMGRP _hide_Ch_RomReadEventMGRP
#include "ffx/atel_chr_cmd.h"
#undef Ch_RomReadEventMGRP
#include "ffx/atel_actor_table.h"
#include "ffx/chr_gs_packet.h"
#include "ffx/chr_motion_names.h"

extern void *g_ChTableByKind[];
extern char g_ChrRomReadSrcFileName[];
extern u8 g_ChrRomTableMemLabel[];
extern char g_ChrEventMgrpMemLabelFmt[];
extern s16 g_ChrRomModuleByKind[];
extern s8 g_ChrRomFileCountByMask[];

void Ch_RomDataReadInit(void)
{
    char unused[0x20];
    int i;
    void **p;
    int size;
    void *buf;

    g_CdSys.selectGroup(0x14);
    i = 0;
    p = g_ChTableByKind;
    do {
        size = g_CdSys.fileSize(i);
        buf = user_malloc(size, MEM_OWNER_SUGI, g_ChrRomReadSrcFileName, 0x19);
        *p = buf;
        Sg_MemSetStr(buf, g_ChrRomTableMemLabel, i);
        g_CdSys.readFile(i, *p, 0, 0);
        i++;
        p++;
    } while (i < 7);
    g_CdSys.sync(0);
}

extern s16 (*g_CdSetModuleFunc)(int);

int Ch_RomGetNum(int id)
{
    int num = id & 0xFFF;
    int kind = (id >> 12) & 0xF;
    int idx = 0;
    int found = 0;
    s16 *tbl;
    int i;
    s16 *p;

    if (kind >= 8) {
        return -1;
    }
    tbl = (s16 *)g_ChTableByKind[kind];
    i = 0;
    if (*tbl > 0) {
        do {
            if (tbl[i + 1] == num) {
                found = 1;
                break;
            }
            i++;
            idx += g_ChrRomFileCountByMask[0xF];
        } while (i < *tbl);
    }
    if (!found) {
        return -1;
    }
    g_CdSetModuleFunc(g_ChrRomModuleByKind[kind]);
    return idx;
}

void Ch_RomReadChrCB(CdReadRequest *req)
{
    Cache_Entry_NotYet(req->user.cache.kind, req->user.cache.key, 0);
}

s32 Ch_ReadSync(int mode)
{
    /* The EE wrapper at 0x113480 preserves a0 across the indirect call. */
    return g_CdReadSyncFunc(mode);
}

extern char g_ChrDataMemLabelFmt[];
extern char g_ChrMgrpMemLabelFmt[];
void *user_mallocTail(int size, int owner, const char *file, int line);
char *ch_create_name(int id);
char *ch_create_chrname(int id);

extern s8 g_ChrSysMotionTblIndex[];
int cd_module_file_sector(int group, int off);
int CDfileSize_CD_EX(int group, int file);

/* Host-side cache of low-poly (c001-c008) system motion tables so high-poly cutscene
 * models (c101-c108), which omit field/battle sys-motion entries in tbl6C, keep all
 * field/battle animations without touching the PS2 heap or CD channels. */
static u32 s_HiPolySysMot[8][8][128];
static u8 s_HiPolySysMotLoaded[8];

int Ch_RomGetNumNoSideEffects(int id)
{
    int num = id & 0xFFF;
    int kind = (id >> 12) & 0xF;
    s16 *tbl;
    int i, idx = 0;

    if (kind >= 8 || g_ChTableByKind[kind] == 0) {
        return -1;
    }
    tbl = (s16 *)g_ChTableByKind[kind];
    for (i = 0; i < *tbl; i++) {
        if (tbl[i + 1] == num) {
            return idx;
        }
        idx += g_ChrRomFileCountByMask[0xF];
    }
    return -1;
}

u32 Ch_HiPolyFallbackSysMotion(int id, int grp, int idx)
{
    int slot;

    if (!(ffxFeatures.weddingYuna || ffxFeatures.fieldYuna) || id < 1 || id > 8 || grp < 0 || grp >= 8 || idx < 0 || idx >= 128) {
        return 0;
    }
    slot = id - 1;
    if (!s_HiPolySysMotLoaded[slot]) {
        int loIdx = Ch_RomGetNumNoSideEffects(id);
        s_HiPolySysMotLoaded[slot] = 1;
        if (loIdx >= 0) {
            int group = g_ChrRomModuleByKind[0];
            int fatIdx = g_CdSys.groupOffsets[group] + loIdx;
            u32 *fat = (u32 *)g_CdSys.fat + fatIdx;
            if (!(*fat & 0x800000)) {
                u32 storedBytes = (((fat[1] & 0x3FFFFF) - (*fat & 0x3FFFFF)) << 11) - ((*fat >> 24) << 3);
                int compressed = (*fat & 0x400000) != 0;
                u32 sector = (u32)cd_module_file_sector(group, loIdx);
                ffxHiPolyLoadSysMotions(sector, storedBytes, compressed, g_ChrSysMotionTblIndex, s_HiPolySysMot[slot]);
            }
        }
    }
    return s_HiPolySysMot[slot][grp][idx];
}

s32 Ch_DataRead(s32 id)
{
    CdReadArgs req;
    char buf[0x40];
    s32 idx;
    s32 size;
    void *mem;
    char *sec;

    if ((u32)Cache_CheckYet(1, id) < 2) {
        return 0;
    }
    idx = -1;
    if (id >= 1 && id <= 8) {
        s32 targetId = -1;
        if ((ffxFeatures.weddingYuna && id == 2) || (ffxFeatures.weddingYuna && ffxFeatures.fieldYuna && id == 1)) {
            targetId = 121;
        } else if (ffxFeatures.fieldYuna && id == 1) {
            targetId = 2;
        }
        if (targetId > 0) {
            s32 hiIdx = Ch_RomGetNum(targetId);
            s32 hiSize = hiIdx >= 0 ? g_CdSys.fileSize(hiIdx) : 0;
            if (hiSize > 0 && (Sg_MemGetMaxFree(0) + Sg_MemGetMaxFree(1)) > hiSize + 0x100000) {
                idx = hiIdx;
            }
        }
    }
    if (idx < 0) {
        idx = Ch_RomGetNum((ffxFeatures.fieldYuna && id == 1) ? 2 : id);
    }
    if (idx < 0 || (size = g_CdSys.fileSize(idx)) == 0) {
        return -1;
    }
    mem = user_mallocTail(((size + 0x8F) & 0xFFFFFF80) - 0x10, MEM_OWNER_SUGI, g_ChrRomReadSrcFileName, 0x60);
    sprintf(buf, g_ChrDataMemLabelFmt, ch_create_section(id), ch_create_name(id));
    Sg_MemSetStr(mem, (u8 *)buf, -1);
    req.kind = 1;
    req.key = id;
    req.value = (sptr)mem;
    g_CdSys.readFile(idx, mem, Ch_RomReadChrCB, &req);
    Cache_Entry(1, id, mem);
    Cache_Entry_NotYet(1, id, 1);
    return 0;
}

s32 Ch_DataReadSync(s32 h)
{
    s32 value0;

    value0 = Cache_CheckYet(1, h);
    if (value0 == 2)
    {
        yiAssert(0, g_ChrDataReadSyncAssertName, g_ChrDataReadSyncErrFmt, ch_create_name(h));
    }
    return value0;
}

s32 Ch_MgrpRead(int id, int grp)
{
    CdReadArgs req;
    char buf[0x40];
    int key = (grp << 16) | id;
    int idx;
    int size;
    void *mem;

    if ((u32)Cache_CheckYet(2, key) < 2) {
        return 0;
    }
    idx = Ch_RomGetNum((ffxFeatures.fieldYuna && id == 1) ? 2 : id);
    if (idx < 0) {
        return -1;
    }
    idx = idx + grp + 1;
    size = g_CdSys.fileSize(idx);
    if (size == 0) {
        return -1;
    }
    if (size == 0x10) {
        return -1;
    }
    mem = user_mallocTail(((size + 0x8F) & 0xFFFFFF80) - 0x10, MEM_OWNER_SUGI, g_ChrRomReadSrcFileName, 0x8B);
    sprintf(buf, g_ChrMgrpMemLabelFmt, ch_create_chrname(id), grp);
    Sg_MemSetStr(mem, (u8 *)buf, -1);
    Sg_MemSetType(mem, MEM_SUGI_MOTION);
    CH_ROM_TRACE(idx, mem);
    req.kind = 2;
    req.key = key;
    req.value = (sptr)mem;
    g_CdSys.readFile(idx, mem, Ch_RomReadChrCB, &req);
    Cache_Entry(2, key, mem);
    Cache_Entry_NotYet(2, key, 1);
    return 0;
}

void Ch_RomReadEventMGRPcb(CdReadRequest *req)
{
    ChN_AddEventMgrp(req->user.event.address, req->user.event.id);
}

s32 Ch_RomReadEventMGRPsync(s32 a)
{
    return g_CdChannelStateFunc(0xC, a);
}

void *Ch_RomReadEventMGRP(int file, int x)
{
    char buf[0x40];
    CdReadArgs req;
    int size;
    void *mem;

    g_CdSys.selectGroup(0xC);
    size = g_CdSys.fileSize(file);
    if (size == 0) {
        return 0;
    }
    if (size == 0x10) {
        return 0;
    }
    Sg_MemSetAlign(0x40);
    mem = user_malloc(size, MEM_OWNER_SUGI, g_ChrRomReadSrcFileName, 0xB0);
    sprintf(buf, g_ChrEventMgrpMemLabelFmt, x);
    Sg_MemSetStr(mem, (u8 *)buf, -1);
    Sg_MemSetType(mem, MEM_SUGI_MOTION);
    CH_ROM_TRACE(file, mem);
    req.key = x;
    req.value = (sptr)mem;
    g_CdSys.readFile(file, mem, Ch_RomReadEventMGRPcb, &req);
    return mem;
}

#ifndef FFX_PARTIAL_EE
/* Ch_RomGetNum selects the CD module by the high nibble of the ID.
 * File counts include the character and one file per enabled motion group. */
s16 g_ChrRomModuleByKind[8] PAL_DATA("chr_rom_modules") = {
    0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0
};
s8 g_ChrRomFileCountByMask[16] PAL_DATA("chr_rom_file_counts") = {
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5
};
#endif
