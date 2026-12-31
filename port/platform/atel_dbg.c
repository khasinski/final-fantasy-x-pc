/* Embedded ATEL remote debug server over localhost TCP (line-delimited JSON).
 * Inspired by Sony's PS2 DECI2 / ATEL debugger: inspect live ATEL workers,
 * disassemble bytecode, inspect/edit variables and registers, set PC and native
 * call breakpoints, pause/step/step_frame/continue, trace calls, and jump events. */

#include "platform.h"
#include "atel_dbg.h"
#include "ffx_features.h"

#include "game_libc.h"
#include "ffx/funcs_battle.h"
#include "ffx/effect_overlay.h"
#include "ffx/globals.h"
#include "ffx/menu_queue.h"
#include "ffx/atel_expansion.h"
#include "ffx/atel_actor_table.h"
#include "ffx/atel_chr_cmd.h"
#include "ffx/funcs_atel.h"
#include "game_libc_end.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
/* Avoid Win32 API name collisions with PS2 EE kernel prototypes from ffx headers. */
#define CreateThread    ffx_win32_CreateThread
#define GetThreadId     ffx_win32_GetThreadId
#define TerminateThread ffx_win32_TerminateThread
#include <winsock2.h>
#include <ws2tcpip.h>
#undef CreateThread
#undef GetThreadId
#undef TerminateThread
typedef SOCKET dbg_sock_t;
#define DBG_INVALID_SOCK INVALID_SOCKET
#define dbg_close_sock(s) closesocket(s)
static int dbg_would_block(void)
{
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINTR;
}
static void dbg_set_nonblock(dbg_sock_t s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int dbg_sock_t;
#define DBG_INVALID_SOCK (-1)
#define dbg_close_sock(s) close(s)
static int dbg_would_block(void)
{
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR;
}
static void dbg_set_nonblock(dbg_sock_t s)
{
    int one = 1;
    ioctl(s, FIONBIO, &one);
}
#endif

/* Game externs used for status and live event jump */
s8 MsBattleGetStatus(void);
void AtelSetEventJumpNoFade(int event, int entry);
int AtelGetScenarioFlag(void);
extern int g_MovieMode, g_TkMenuMainMode;

int ffxAtelDbgActive = 0;

enum {
    DBG_CTRL_COUNT = 7,
    DBG_MAX_BPS = 64,
    DBG_MAX_WATCHES = 16,
    DBG_RX_CAP = 8192,
    DBG_TX_CAP = 65536
};

typedef enum {
    BP_NONE = 0,
    BP_PC = 1,
    BP_NATIVE = 2,
    BP_VSYNC = 3
} BpKind;

static const char *bp_kind_name(BpKind kind)
{
    switch (kind) {
    case BP_PC: return "pc";
    case BP_NATIVE: return "native";
    case BP_VSYNC: return "vsync";
    default: return "none";
    }
}

typedef struct {
    int id;
    BpKind kind;
    u32 value;      /* PC offset for BP_PC, native func ID for BP_NATIVE */
    int worker;     /* -1 = any */
    int ctrl;       /* -1 = any */
    int eventId;    /* -1 = any */
    int enabled;
    u32 hits;
} DbgBreakpoint;

typedef struct {
    int id;
    int enabled;
    char bank[24];  /* save, event, common, battle, private, shared, mem */
    int ctrl;
    int worker;
    u32 offset;     /* byte offset in bank, or EE address when bank == "mem" */
    int width;      /* 1, 2, or 4 */
    s64 lastVal;
    int hasLast;
    u32 hits;
} DbgWatchpoint;

static dbg_sock_t s_listenSock = DBG_INVALID_SOCK;
static dbg_sock_t s_clientSock = DBG_INVALID_SOCK;
static int s_port = 19999;

static char s_rxBuf[DBG_RX_CAP];
static size_t s_rxLen = 0;

static DbgBreakpoint s_bps[DBG_MAX_BPS];
static int s_nextBpId = 1;

static DbgWatchpoint s_watches[DBG_MAX_WATCHES];
static int s_nextWatchId = 1;
static int s_watchCount = 0;

static int s_paused = 0;
static int s_pauseRequested = 0;
static int s_stepOpcodes = 0;
static int s_stepFrames = 0;
static int s_trace = 0;
static const char *s_pauseReason = "none";

/* Current execution context when inside ffxAtelDbgBeforeOp */
static int s_inOp = 0;
static int s_curCtrl = -1;
static int s_curWorker = -1;
static int s_curPc = -1;
static int s_curOp = -1;
static int s_curArg = -1;

/* Pending event jump (executed safely at vsync) */
static int s_pendingJump = 0;
static int s_pendingJumpEvent = 0;
static int s_pendingJumpEntry = 0;

/* Trace change tracking */
static int s_lastEventId = -1;
static int s_lastMapId = -1;

/* ---- dynamic string builder for JSON responses ---- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_init(StrBuf *sb, size_t cap)
{
    sb->data = (char *)malloc(cap);
    sb->len = 0;
    sb->cap = sb->data ? cap : 0;
    if (sb->data) {
        sb->data[0] = '\0';
    }
}

static void sb_free(StrBuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = sb->cap = 0;
}

static void sb_ensure(StrBuf *sb, size_t extra)
{
    if (!sb->data || sb->len + extra + 1 <= sb->cap) {
        return;
    }
    size_t newCap = sb->cap * 2;
    while (newCap < sb->len + extra + 1) {
        newCap *= 2;
    }
    char *p = (char *)realloc(sb->data, newCap);
    if (!p) {
        return;
    }
    sb->data = p;
    sb->cap = newCap;
}

static void sb_appendf(StrBuf *sb, const char *fmt, ...)
{
    if (!sb->data) {
        return;
    }
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_ensure(sb, (size_t)n);
        if (sb->len + (size_t)n + 1 <= sb->cap) {
            vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, ap2);
            sb->len += (size_t)n;
        }
    }
    va_end(ap2);
}

static void sb_append_float(StrBuf *sb, float v)
{
    if (isnan(v) || isinf(v)) {
        sb_appendf(sb, "null");
    } else {
        sb_appendf(sb, "%.6g", (double)v);
    }
}

/* ---- socket I/O ---- */

static void close_client(void)
{
    if (s_clientSock != DBG_INVALID_SOCK) {
        dbg_close_sock(s_clientSock);
        s_clientSock = DBG_INVALID_SOCK;
        s_rxLen = 0;
        /* Never leave the game frozen if the debugger disconnects */
        s_paused = 0;
        s_pauseRequested = 0;
        s_stepOpcodes = 0;
        s_stepFrames = 0;
        s_trace = 0;
        ffxLog("atel_dbg: client disconnected");
    }
}

static void send_raw(const char *data, size_t len)
{
    if (s_clientSock == DBG_INVALID_SOCK || !data || len == 0) {
        return;
    }
    size_t sent = 0;
    int retries = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = send(s_clientSock, data + sent, (int)(len - sent), 0);
#elif defined(MSG_NOSIGNAL)
        ssize_t n = send(s_clientSock, data + sent, len - sent, MSG_NOSIGNAL);
#else
        ssize_t n = send(s_clientSock, data + sent, len - sent, 0);
#endif
        if (n > 0) {
            sent += (size_t)n;
            retries = 0;
        } else if (n < 0 && dbg_would_block()) {
            if (++retries > 200) {
                close_client();
                return;
            }
#ifndef _WIN32
            if (s_clientSock >= FD_SETSIZE) {
                close_client();
                return;
            }
#endif
            fd_set wfds;
            struct timeval tv;
            FD_ZERO(&wfds);
            FD_SET(s_clientSock, &wfds);
            tv.tv_sec = 0;
            tv.tv_usec = 5000;
            select((int)s_clientSock + 1, NULL, &wfds, NULL, &tv);
        } else {
            close_client();
            return;
        }
    }
}

static void send_line(const char *json)
{
    if (!json) {
        return;
    }
    send_raw(json, strlen(json));
    send_raw("\n", 1);
}

static void send_eventf(const char *fmt, ...)
{
    if (s_clientSock == DBG_INVALID_SOCK) {
        return;
    }
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(buf) - 1) {
            n = (int)sizeof(buf) - 2;
        }
        buf[n] = '\n';
        send_raw(buf, (size_t)n + 1);
    }
}

static void accept_if_ready(void)
{
    if (s_listenSock == DBG_INVALID_SOCK) {
        return;
    }
    struct sockaddr_in addr;
    socklen_t alen = sizeof(addr);
    dbg_sock_t c = accept(s_listenSock, (struct sockaddr *)&addr, &alen);
    if (c == DBG_INVALID_SOCK) {
        return;
    }
    if (s_clientSock != DBG_INVALID_SOCK) {
        /* Replace existing client cleanly */
        close_client();
    }
    dbg_set_nonblock(c);
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof(one));
#endif
    s_clientSock = c;
    s_rxLen = 0;
    ffxLog("atel_dbg: client connected");
}

/* ---- minimal flat-JSON & plain-text field extractors ---- */

static int json_get_string(const char *json, const char *key, char *out, size_t cap)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) {
        return 0;
    }
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) {
        p++;
    }
    if (*p != '"') {
        return 0;
    }
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) {
        if (*p == '\\' && p[1]) {
            p++;
        }
        out[i++] = *p++;
    }
    out[i] = '\0';
    return 1;
}

static int json_get_int(const char *json, const char *key, long *out)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) {
        return 0;
    }
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) {
        p++;
    }
    if (*p == 't' && !strncmp(p, "true", 4)) {
        *out = 1;
        return 1;
    }
    if (*p == 'f' && !strncmp(p, "false", 5)) {
        *out = 0;
        return 1;
    }
    if (*p == '"') {
        p++;
    }
    char *end = NULL;
    long v = strtol(p, &end, 0);
    if (end == p) {
        return 0;
    }
    *out = v;
    return 1;
}

/* ---- ATEL VM safe helpers ---- */

static int ctrl_is_active(int ctrlId, EvGameState **outCtrl)
{
    if (ctrlId < 0 || ctrlId >= DBG_CTRL_COUNT) {
        return 0;
    }
    EvGameState *w = AtelGetCtrlWork(ctrlId);
    if (!w || !(w->flags.byte & 1) || !w->actorWork || w->actorCount == 0) {
        return 0;
    }
    if (outCtrl) {
        *outCtrl = w;
    }
    return 1;
}

static Actor *safe_get_actor(int ctrlId, int workerId, EvGameState **savedCtrl)
{
    EvGameState *w = NULL;
    if (!ctrl_is_active(ctrlId, &w)) {
        return NULL;
    }
    if (workerId < 0 || workerId >= (int)w->actorCount) {
        return NULL;
    }
    *savedCtrl = AtelChangeCurrentCtrl(ctrlId);
    Actor *a = AtelGetBasicWork(workerId);
    if (!a || !a->hdr || !a->blob) {
        AtelSetCurrentCtrl(*savedCtrl);
        *savedCtrl = NULL;
        return NULL;
    }
    return a;
}

static int get_pc_offset(Actor *a, ActorBind *bind, u32 *outCodeBytes)
{
    if (!a || !bind || !a->blob || !bind->pc) {
        if (outCodeBytes) {
            *outCodeBytes = 0;
        }
        return -1;
    }
    u8 *codeBase = (u8 *)a->blob + a->blob->codeOffset;
    u32 codeBytes = a->blob->codeBytes;
    if (outCodeBytes) {
        *outCodeBytes = codeBytes;
    }
    sptr off = (sptr)((u8 *)bind->pc - codeBase);
    if (off < 0 || (u32)off >= codeBytes) {
        return -1;
    }
    return (int)off;
}

static int get_wait_func(Actor *a, ActorBind *bind)
{
    if (!a || !bind || !bind->externalState || !a->blob || !bind->pc) {
        return -1;
    }
    u32 codeBytes = 0;
    int off = get_pc_offset(a, bind, &codeBytes);
    if (off < 0 || (u32)(off + 3) > codeBytes) {
        return -1;
    }
    u8 *p = (u8 *)a->blob + a->blob->codeOffset + off;
    u8 op = p[0] & 0x7F;
    if (op == 0x35 || op == 0x58) {
        return (int)(p[1] | (p[2] << 8));
    }
    return -1;
}

static u8 *resolve_var_bank(const char *bank, int ctrlId, int workerId, u32 *outSize)
{
    SaveData *save = TkGetSaveEventAddress();
    *outSize = 0;

    if (!strcmp(bank, "save")) {
        if (!save) {
            return NULL;
        }
        *outSize = ATEL_SAVE_VAR_BYTES;
        return save->eventVars.bytes;
    }
    if (!strcmp(bank, "common")) {
        EvGameState *w = NULL;
        if (ctrl_is_active(ctrlId, &w) && w->externalVars) {
            *outSize = 0x1000;
            return (u8 *)w->externalVars;
        }
        if (save) {
            *outSize = sizeof(save->x11EC);
            return save->x11EC;
        }
        return NULL;
    }
    if (!strcmp(bank, "flags")) {
        if (!save) {
            return NULL;
        }
        *outSize = sizeof(save->eventFlags);
        return save->eventFlags;
    }
    if (!strcmp(bank, "share")) {
        EvGameState *w = NULL;
        if (!ctrl_is_active(ctrlId, &w)) {
            return NULL;
        }
        ScrBlobQ *blob = w->script;
        if (!blob && w->scripts) {
            blob = w->scripts[0];
        }
        if (!blob || blob->sharedVarsOffset <= 0 || blob->sharedVarsOffset >= blob->byteSize) {
            return NULL;
        }
        u32 avail = (u32)(blob->byteSize - blob->sharedVarsOffset);
        if (avail > 0x4000) {
            avail = 0x4000;
        }
        *outSize = avail;
        return (u8 *)blob + blob->sharedVarsOffset;
    }
    if (!strcmp(bank, "private") || !strcmp(bank, "local")) {
        EvGameState *saved = NULL;
        Actor *a = safe_get_actor(ctrlId, workerId, &saved);
        if (!a) {
            return NULL;
        }
        u8 *ptr = NULL;
        int n = a->hdr->localBytes;
        if (a->localVars) {
            ptr = (u8 *)a->localVars;
        } else if (a->hdr->localsOffset != 0) {
            ptr = (u8 *)a->blob + a->hdr->localsOffset;
        }
        AtelSetCurrentCtrl(saved);
        if (!ptr || n <= 0) {
            return NULL;
        }
        *outSize = (u32)n;
        return ptr;
    }
    return NULL;
}

/* ---- command handlers ---- */

static void start_reply(StrBuf *sb, long id, int ok)
{
    if (id >= 0) {
        sb_appendf(sb, "{\"id\":%ld,\"ok\":%s", id, ok ? "true" : "false");
    } else {
        sb_appendf(sb, "{\"ok\":%s", ok ? "true" : "false");
    }
}

static void send_error(long id, const char *msg)
{
    StrBuf sb;
    sb_init(&sb, 256);
    start_reply(&sb, id, 0);
    sb_appendf(&sb, ",\"error\":\"%s\"}", msg);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_status(long id)
{
    SaveData *save = TkGetSaveEventAddress();
    int activeCtrls = 0;
    int totalWorkers = 0;
    int bpCount = 0;
    extern s16 Sg_GetBlur(void);
    extern s32 Sg_GetFocusEnable(void);
    extern s16 g_SgFilterActiveMask;
    int openMsgWindows = 0;
    for (int i = 0; i < TO_MESSAGE_SLOTS; i++) {
        const MessageWindowSet *mw = g_TOMessageWindows[i];
        if (mw && mw->active && ((mw->window && mw->window->active) || (mw->message && mw->message->open))) {
            openMsgWindows++;
        }
    }
    for (int c = 0; c < DBG_CTRL_COUNT; c++) {
        EvGameState *w = NULL;
        if (ctrl_is_active(c, &w)) {
            activeCtrls++;
            totalWorkers += (int)w->actorCount;
        }
    }
    for (int i = 0; i < DBG_MAX_BPS; i++) {
        if (s_bps[i].kind != BP_NONE) {
            bpCount++;
        }
    }

    StrBuf sb;
    sb_init(&sb, 1024);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"event_effect\":%d", (int)MsEventEffectGetStat());
    sb_appendf(&sb,
               ",\"vsync\":%u,\"frame\":%u,\"event_id\":%d,\"map_id\":%d,"
               "\"story_progress\":%d,\"battle_status\":%d,\"movie_mode\":%d,\"menu_mode\":%d,"
               "\"paused\":%s,\"pause_reason\":\"%s\",\"trace\":%s,\"bp_count\":%d,"
               "\"active_controllers\":%d,\"total_workers\":%d,\"open_message_windows\":%d,"
               "\"blur\":%d,\"filter_mask\":%d,\"focus_enable\":%d,"
               "\"cur_ctrl\":%d,\"cur_worker\":%d,\"cur_pc\":%d,\"cur_op\":%d,\"cur_arg\":%d}",
               ffxVsyncCount, ffxFrameCount,
               save ? (int)save->location.eventId : -1,
               save ? (int)save->location.map : -1,
               save ? (int)save->eventVars.fields.storyProgress : 0,
               (int)MsBattleGetStatus(), g_MovieMode, g_TkMenuMainMode,
               s_paused ? "true" : "false", s_pauseReason,
               s_trace ? "true" : "false", bpCount,
               activeCtrls, totalWorkers, openMsgWindows,
               (int)Sg_GetBlur(), (int)g_SgFilterActiveMask, (int)Sg_GetFocusEnable(),
               s_curCtrl, s_curWorker, s_curPc, s_curOp, s_curArg);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_workers(long id, int filterCtrl)
{
    StrBuf sb;
    sb_init(&sb, 8192);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"workers\":[");
    int first = 1;

    int cStart = (filterCtrl >= 0 && filterCtrl < DBG_CTRL_COUNT) ? filterCtrl : 0;
    int cEnd = (filterCtrl >= 0 && filterCtrl < DBG_CTRL_COUNT) ? filterCtrl + 1 : DBG_CTRL_COUNT;

    for (int c = cStart; c < cEnd; c++) {
        EvGameState *w = NULL;
        if (!ctrl_is_active(c, &w)) {
            continue;
        }
        EvGameState *saved = AtelChangeCurrentCtrl(c);
        int count = (int)w->actorCount;
        for (int i = 0; i < count; i++) {
            Actor *a = AtelGetBasicWork(i);
            if (!a || !a->hdr || !a->blob) {
                continue;
            }
            ActorBind *bind = AtelGetSlotBind(a, a->slotIdx);
            u32 codeBytes = 0;
            int pcOff = get_pc_offset(a, bind, &codeBytes);
            int waitFunc = get_wait_func(a, bind);
            int chrId = a->character ? (int)a->character->id : -1;
            int pcId = (a->boundPcId == ATEL_PC_NONE) ? -1 : (int)a->boundPcId;

            if (!first) {
                sb_appendf(&sb, ",");
            }
            first = 0;
            sb_appendf(&sb,
                       "{\"ctrl\":%d,\"id\":%d,\"type\":%u,\"entry\":%u,\"slot\":%u,"
                       "\"pc\":%d,\"code_bytes\":%u,\"enabled\":%u,\"init_done\":%u,"
                       "\"exec_state\":%u,\"wait_kind\":%u,\"ext_state\":%u,\"wait_func\":%d,"
                       "\"stack_depth\":%d,\"call_depth\":%d,\"bind_type\":%u,\"bind_id\":%u,"
                       "\"chr_id\":%d,\"pc_id\":%d}",
                       c, i, (unsigned)a->hdr->type, (unsigned)a->signalEntry, (unsigned)a->slotIdx,
                       pcOff, codeBytes,
                       (unsigned)a->flags34.b.enabled, (unsigned)a->flags34.b.initDone,
                       (unsigned)a->flags34.b.execState,
                       bind ? (unsigned)bind->waitKind : 0u,
                       bind ? (unsigned)bind->externalState : 0u,
                       waitFunc,
                       a->stack.argc,
                       bind ? (int)bind->callDepth : 0,
                       (unsigned)a->bindingType, (unsigned)a->bindingId,
                       chrId, pcId);
        }
        AtelSetCurrentCtrl(saved);
    }
    sb_appendf(&sb, "]}");
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_disasm(long id, int ctrlId, int workerId, int count, int pcOverride)
{
    if (count <= 0) {
        count = 16;
    }
    if (count > 128) {
        count = 128;
    }
    EvGameState *saved = NULL;
    Actor *a = safe_get_actor(ctrlId, workerId, &saved);
    if (!a) {
        send_error(id, "invalid controller or worker");
        return;
    }
    ActorBind *bind = AtelGetSlotBind(a, a->slotIdx);
    u32 codeBytes = 0;
    int curPc = get_pc_offset(a, bind, &codeBytes);
    int startPc = (pcOverride >= 0) ? pcOverride : curPc;
    if (startPc < 0 || (u32)startPc >= codeBytes) {
        AtelSetCurrentCtrl(saved);
        send_error(id, "worker PC out of range");
        return;
    }

    u8 *codeBase = (u8 *)a->blob + a->blob->codeOffset;
    StrBuf sb;
    sb_init(&sb, 4096);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"ctrl\":%d,\"worker\":%d,\"pc\":%d,\"code_bytes\":%u,\"instructions\":[",
               ctrlId, workerId, curPc, codeBytes);

    int pos = startPc;
    for (int n = 0; n < count && (u32)pos < codeBytes; n++) {
        u8 raw = codeBase[pos];
        int hasArg = (raw & 0x80) != 0;
        u8 op = raw & 0x7F;
        int size = hasArg ? 3 : 1;
        if ((u32)(pos + size) > codeBytes) {
            break;
        }
        u32 arg = hasArg ? (u32)(codeBase[pos + 1] | (codeBase[pos + 2] << 8)) : 0;

        if (n > 0) {
            sb_appendf(&sb, ",");
        }
        sb_appendf(&sb, "{\"pc\":%d,\"raw_op\":%u,\"op\":%u,\"has_arg\":%s,\"arg\":%u,\"size\":%d,\"is_pc\":%s",
                   pos, (unsigned)raw, (unsigned)op, hasArg ? "true" : "false", arg, size,
                   (pos == curPc) ? "true" : "false");
        if (hasArg) {
            sb_appendf(&sb, ",\"bytes\":\"%02x%02x%02x\"", codeBase[pos], codeBase[pos + 1], codeBase[pos + 2]);
        } else {
            sb_appendf(&sb, ",\"bytes\":\"%02x\"", codeBase[pos]);
        }

        /* Annotate constants and jump targets when in range */
        if (op == 0x2D && arg < a->hdr->intConstantCount && a->hdr->intConstantsOffset) {
            int val = ((int *)((u8 *)a->blob + a->hdr->intConstantsOffset))[arg];
            sb_appendf(&sb, ",\"const_int\":%d", val);
        } else if (op == 0x2F && arg < a->hdr->floatConstantCount && a->hdr->floatConstantsOffset) {
            float val = ((float *)((u8 *)a->blob + a->hdr->floatConstantsOffset))[arg];
            sb_appendf(&sb, ",\"const_float\":");
            sb_append_float(&sb, val);
        } else if ((op == 0x30 || op == 0x31 || op == 0x32 || op == 0x55 || op == 0x56 || op == 0x57) &&
                   arg < a->hdr->jumpTargetCount && a->hdr->jumpTargetsOffset) {
            int target = ((int *)((u8 *)a->blob + a->hdr->jumpTargetsOffset))[arg];
            sb_appendf(&sb, ",\"jump_target\":%d", target);
        }
        sb_appendf(&sb, "}");
        pos += size;
    }

    AtelSetCurrentCtrl(saved);
    sb_appendf(&sb, "]}");
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_regs(long id, int ctrlId, int workerId)
{
    EvGameState *saved = NULL;
    Actor *a = safe_get_actor(ctrlId, workerId, &saved);
    if (!a) {
        send_error(id, "invalid controller or worker");
        return;
    }
    ActorBind *bind = AtelGetSlotBind(a, a->slotIdx);
    u32 codeBytes = 0;
    int curPc = get_pc_offset(a, bind, &codeBytes);
    int waitFunc = get_wait_func(a, bind);

    StrBuf sb;
    sb_init(&sb, 4096);
    start_reply(&sb, id, 1);
    sb_appendf(&sb,
               ",\"ctrl\":%d,\"worker\":%d,\"slot\":%u,\"pc\":%d,\"entry\":%u,"
               "\"wait_kind\":%u,\"ext_state\":%u,\"wait_func\":%d,\"call_depth\":%d,",
               ctrlId, workerId, (unsigned)a->slotIdx, curPc, (unsigned)a->signalEntry,
               bind ? (unsigned)bind->waitKind : 0u,
               bind ? (unsigned)bind->externalState : 0u,
               waitFunc, bind ? (int)bind->callDepth : 0);

    sb_appendf(&sb, "\"return_offsets\":[");
    for (int i = 0; i < 4; i++) {
        sb_appendf(&sb, "%s%u", i ? "," : "", bind ? bind->returnOffsets[i] : 0u);
    }
    sb_appendf(&sb, "],\"call_actors\":[");
    for (int i = 0; i < 4; i++) {
        sb_appendf(&sb, "%s%u", i ? "," : "", bind ? (unsigned)bind->callActors[i] : 0u);
    }
    sb_appendf(&sb, "],\"int_regs\":[");
    for (int i = 0; i < ATEL_INT_REGS; i++) {
        sb_appendf(&sb, "%s%d", i ? "," : "", a->intRegs[i]);
    }
    sb_appendf(&sb, "],\"float_regs\":[");
    for (int i = 0; i < ATEL_FLOAT_REGS; i++) {
        if (i) {
            sb_appendf(&sb, ",");
        }
        sb_append_float(&sb, a->floatRegs[i]);
    }
    sb_appendf(&sb, "],\"bind_int_regs\":[%d,%d],\"bind_float_reg\":",
               bind ? bind->intRegs[0] : 0, bind ? bind->intRegs[1] : 0);
    sb_append_float(&sb, bind ? bind->floatReg : 0.0f);

    sb_appendf(&sb, ",\"script_args\":[");
    for (int i = 0; i < ATEL_ACTOR_ARGS; i++) {
        sb_appendf(&sb, "%s%d", i ? "," : "", a->scriptValues.args[i]);
    }
    sb_appendf(&sb, "],\"script_scalar\":%d,\"stack\":[", a->scriptValues.scalar);

    int depth = a->stack.argc;
    if (depth < 0) {
        depth = 0;
    }
    if (depth > ATEL_STACK_SLOTS) {
        depth = ATEL_STACK_SLOTS;
    }
    for (int i = 0; i < depth; i++) {
        if (i) {
            sb_appendf(&sb, ",");
        }
        if (a->stack.tag[i] == ATEL_STACK_FLOAT) {
            sb_appendf(&sb, "{\"type\":\"float\",\"value\":");
            sb_append_float(&sb, a->stack.values[i].real);
            sb_appendf(&sb, "}");
        } else {
            sb_appendf(&sb, "{\"type\":\"int\",\"value\":%lld}", (long long)a->stack.values[i].integer);
        }
    }
    sb_appendf(&sb, "]}");
    AtelSetCurrentCtrl(saved);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_vars(long id, const char *bank, int ctrlId, int workerId, int start, int count, int width)
{
    if (width != 1 && width != 2 && width != 4) {
        width = 1;
    }
    if (start < 0) {
        start = 0;
    }
    if (count <= 0) {
        count = 64;
    }
    if (count > 512) {
        count = 512;
    }
    u32 totalSize = 0;
    u8 *base = resolve_var_bank(bank, ctrlId, workerId, &totalSize);
    if (!base || totalSize == 0) {
        send_error(id, "variable bank unavailable");
        return;
    }

    StrBuf sb;
    sb_init(&sb, 4096);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"bank\":\"%s\",\"start\":%d,\"width\":%d,\"total_size\":%u,\"values\":[",
               bank, start, width, totalSize);

    int emitted = 0;
    for (int i = 0; i < count; i++) {
        u64 off64 = (u64)(u32)start + (u64)(u32)i * (u64)(u32)width;
        if (off64 + (u64)(u32)width > (u64)totalSize) {
            break;
        }
        u32 off = (u32)off64;
        u32 val = 0;
        if (width == 1) {
            val = base[off];
        } else if (width == 2) {
            val = (u32)base[off] | ((u32)base[off + 1] << 8);
        } else {
            val = (u32)base[off] | ((u32)base[off + 1] << 8) |
                  ((u32)base[off + 2] << 16) | ((u32)base[off + 3] << 24);
        }
        sb_appendf(&sb, "%s%u", emitted ? "," : "", val);
        emitted++;
    }
    sb_appendf(&sb, "],\"count\":%d}", emitted);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_setvar(long id, const char *bank, int ctrlId, int workerId, int index, long value, int width)
{
    if (width != 1 && width != 2 && width != 4) {
        width = 1;
    }
    u32 totalSize = 0;
    u8 *base = resolve_var_bank(bank, ctrlId, workerId, &totalSize);
    if (!base || totalSize == 0) {
        send_error(id, "variable bank unavailable");
        return;
    }
    if (index < 0 || (u32)width > totalSize || (u32)index > totalSize - (u32)width) {
        send_error(id, "variable index out of range");
        return;
    }
    u32 oldVal = 0;
    u32 newVal = (u32)value;
    if (width == 1) {
        oldVal = base[index];
        base[index] = (u8)(newVal & 0xFF);
        newVal &= 0xFF;
    } else if (width == 2) {
        oldVal = (u32)base[index] | ((u32)base[index + 1] << 8);
        base[index] = (u8)(newVal & 0xFF);
        base[index + 1] = (u8)((newVal >> 8) & 0xFF);
        newVal &= 0xFFFF;
    } else {
        oldVal = (u32)base[index] | ((u32)base[index + 1] << 8) |
                 ((u32)base[index + 2] << 16) | ((u32)base[index + 3] << 24);
        base[index] = (u8)(newVal & 0xFF);
        base[index + 1] = (u8)((newVal >> 8) & 0xFF);
        base[index + 2] = (u8)((newVal >> 16) & 0xFF);
        base[index + 3] = (u8)((newVal >> 24) & 0xFF);
    }

    StrBuf sb;
    sb_init(&sb, 256);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"bank\":\"%s\",\"index\":%d,\"width\":%d,\"old_value\":%u,\"value\":%u}",
               bank, index, width, oldVal, newVal);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_bp_add(long id, const char *kindStr, u32 value, int worker, int ctrl, int eventId)
{
    BpKind kind = BP_NONE;
    if (!strcmp(kindStr, "pc")) {
        kind = BP_PC;
    } else if (!strcmp(kindStr, "native") || !strcmp(kindStr, "call") || !strcmp(kindStr, "func")) {
        kind = BP_NATIVE;
    } else if (!strcmp(kindStr, "vsync")) {
        kind = BP_VSYNC;
    } else {
        send_error(id, "breakpoint kind must be 'pc', 'native', or 'vsync'");
        return;
    }

    int slot = -1;
    for (int i = 0; i < DBG_MAX_BPS; i++) {
        if (s_bps[i].kind == BP_NONE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        send_error(id, "breakpoint table full");
        return;
    }

    DbgBreakpoint *bp = &s_bps[slot];
    bp->id = s_nextBpId++;
    bp->kind = kind;
    bp->value = value;
    bp->worker = worker;
    bp->ctrl = ctrl;
    bp->eventId = eventId;
    bp->enabled = 1;
    bp->hits = 0;

    StrBuf sb;
    sb_init(&sb, 512);
    start_reply(&sb, id, 1);
    sb_appendf(&sb,
               ",\"bp\":{\"id\":%d,\"kind\":\"%s\",\"value\":%u,\"worker\":%d,"
               "\"ctrl\":%d,\"event\":%d,\"enabled\":true,\"hits\":0}}",
               bp->id, bp_kind_name(kind), bp->value, bp->worker, bp->ctrl, bp->eventId);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_bp_del(long id, int bpId, int all)
{
    int removed = 0;
    for (int i = 0; i < DBG_MAX_BPS; i++) {
        if (s_bps[i].kind != BP_NONE && (all || s_bps[i].id == bpId)) {
            s_bps[i].kind = BP_NONE;
            removed++;
        }
    }
    if (!all && removed == 0) {
        send_error(id, "breakpoint not found");
        return;
    }
    StrBuf sb;
    sb_init(&sb, 128);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"removed\":%d}", removed);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_bp_list(long id)
{
    StrBuf sb;
    sb_init(&sb, 2048);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"breakpoints\":[");
    int first = 1;
    for (int i = 0; i < DBG_MAX_BPS; i++) {
        const DbgBreakpoint *bp = &s_bps[i];
        if (bp->kind == BP_NONE) {
            continue;
        }
        sb_appendf(&sb,
                   "%s{\"id\":%d,\"kind\":\"%s\",\"value\":%u,\"worker\":%d,"
                   "\"ctrl\":%d,\"event\":%d,\"enabled\":%s,\"hits\":%u}",
                   first ? "" : ",", bp->id, bp_kind_name(bp->kind),
                   bp->value, bp->worker, bp->ctrl, bp->eventId,
                   bp->enabled ? "true" : "false", bp->hits);
        first = 0;
    }
    sb_appendf(&sb, "]}");
    send_line(sb.data);
    sb_free(&sb);
}

/* ---- variable / memory watchpoints ---- */

static int read_watch_val(const DbgWatchpoint *w, s64 *out)
{
    u8 *ptr = NULL;
    if (!strcmp(w->bank, "mem")) {
        if ((u32)w->width > 0x02000000u || w->offset > 0x02000000u - (u32)w->width) {
            return 0;
        }
        ptr = (u8 *)EE_ADDR(w->offset);
    } else {
        u32 totalSize = 0;
        u8 *base = resolve_var_bank(w->bank, w->ctrl, w->worker, &totalSize);
        if (!base || (u32)w->width > totalSize || w->offset > totalSize - (u32)w->width) {
            return 0;
        }
        ptr = base + w->offset;
    }
    if (w->width == 1) {
        *out = (s64)ptr[0];
    } else if (w->width == 2) {
        u16 v = (u16)(ptr[0] | ((u16)ptr[1] << 8));
        *out = (s64)v;
    } else {
        u32 v = (u32)ptr[0] | ((u32)ptr[1] << 8) | ((u32)ptr[2] << 16) | ((u32)ptr[3] << 24);
        *out = (s64)(s32)v;
    }
    return 1;
}

static void recount_watches(void)
{
    int n = 0;
    for (int i = 0; i < DBG_MAX_WATCHES; i++) {
        if (s_watches[i].enabled) {
            n++;
        }
    }
    s_watchCount = n;
}

static void cmd_watch_add(long id, const char *bank, int ctrl, int worker, u32 offset, int width)
{
    if (width != 1 && width != 2 && width != 4) {
        width = 2;
    }
    int slot = -1;
    for (int i = 0; i < DBG_MAX_WATCHES; i++) {
        if (!s_watches[i].enabled) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        send_error(id, "watchpoint table full (max 16)");
        return;
    }
    DbgWatchpoint *w = &s_watches[slot];
    memset(w, 0, sizeof(*w));
    w->id = s_nextWatchId++;
    w->enabled = 1;
    snprintf(w->bank, sizeof(w->bank), "%s", bank && *bank ? bank : "save");
    w->ctrl = ctrl;
    w->worker = worker;
    w->offset = offset;
    w->width = width;
    w->hasLast = read_watch_val(w, &w->lastVal);
    recount_watches();

    StrBuf sb;
    sb_init(&sb, 256);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"watch_id\":%d,\"bank\":\"%s\",\"offset\":%u,\"width\":%d,\"value\":%lld}",
               w->id, w->bank, w->offset, w->width, (long long)w->lastVal);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_watch_del(long id, int watchId, int all)
{
    int removed = 0;
    for (int i = 0; i < DBG_MAX_WATCHES; i++) {
        if (s_watches[i].enabled && (all || s_watches[i].id == watchId)) {
            s_watches[i].enabled = 0;
            removed++;
        }
    }
    recount_watches();
    if (!all && removed == 0) {
        send_error(id, "watchpoint not found");
        return;
    }
    StrBuf sb;
    sb_init(&sb, 128);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"removed\":%d}", removed);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_watch_list(long id)
{
    StrBuf sb;
    sb_init(&sb, 2048);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"watches\":[");
    int first = 1;
    for (int i = 0; i < DBG_MAX_WATCHES; i++) {
        DbgWatchpoint *w = &s_watches[i];
        if (!w->enabled) {
            continue;
        }
        s64 cur = w->lastVal;
        read_watch_val(w, &cur);
        sb_appendf(&sb,
                   "%s{\"id\":%d,\"bank\":\"%s\",\"ctrl\":%d,\"worker\":%d,"
                   "\"offset\":%u,\"width\":%d,\"value\":%lld,\"hits\":%u}",
                   first ? "" : ",", w->id, w->bank, w->ctrl, w->worker,
                   w->offset, w->width, (long long)cur, w->hits);
        first = 0;
    }
    sb_appendf(&sb, "]}");
    send_line(sb.data);
    sb_free(&sb);
}

/* ---- live bytecode patch & script hot-reload ---- */

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void cmd_patch(long id, int ctrlId, int workerId, u32 offset, const char *hex)
{
    EvGameState *saved = NULL;
    Actor *a = safe_get_actor(ctrlId, workerId, &saved);
    if (!a || !a->blob) {
        if (saved) AtelSetCurrentCtrl(saved);
        send_error(id, "invalid controller or worker");
        return;
    }
    ActorBind *bind = AtelGetSlotBind(a, a->slotIdx);
    u32 codeBytes = 0;
    get_pc_offset(a, bind, &codeBytes);
    u8 *codeBase = (u8 *)a->blob + a->blob->codeOffset;

    u8 newBuf[256];
    size_t nBytes = 0;
    const char *p = hex;
    while (*p && nBytes < sizeof(newBuf)) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        int hi = hex_nibble(p[0]);
        int lo = p[1] ? hex_nibble(p[1]) : -1;
        if (hi < 0 || lo < 0) {
            AtelSetCurrentCtrl(saved);
            send_error(id, "invalid hex bytes");
            return;
        }
        newBuf[nBytes++] = (u8)((hi << 4) | lo);
        p += 2;
    }
    if (nBytes == 0 || (u32)nBytes > codeBytes || offset > codeBytes - (u32)nBytes) {
        AtelSetCurrentCtrl(saved);
        send_error(id, "patch range out of bounds");
        return;
    }

    StrBuf sb;
    sb_init(&sb, 1024);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"ctrl\":%d,\"worker\":%d,\"offset\":%u,\"length\":%u,\"old_bytes\":\"",
               ctrlId, workerId, offset, (unsigned)nBytes);
    for (size_t i = 0; i < nBytes; i++) {
        sb_appendf(&sb, "%02x", codeBase[offset + i]);
    }
    memcpy(codeBase + offset, newBuf, nBytes);
    sb_appendf(&sb, "\",\"new_bytes\":\"");
    for (size_t i = 0; i < nBytes; i++) {
        sb_appendf(&sb, "%02x", codeBase[offset + i]);
    }
    sb_appendf(&sb, "\"}");
    AtelSetCurrentCtrl(saved);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_reload(long id, int ctrlId, int workerId, const char *path)
{
    if (!path || !*path) {
        SaveData *save = TkGetSaveEventAddress();
        if (!save) {
            send_error(id, "save data unavailable");
            return;
        }
        s_pendingJump = 1;
        s_pendingJumpEvent = (int)save->location.eventId;
        s_pendingJumpEntry = 0;
        s_paused = 0;
        s_pauseRequested = 0;
        StrBuf sb;
        sb_init(&sb, 192);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"mode\":\"event_reload\",\"event_id\":%d}", s_pendingJumpEvent);
        send_line(sb.data);
        sb_free(&sb);
        return;
    }

    EvGameState *saved = NULL;
    Actor *a = safe_get_actor(ctrlId, workerId, &saved);
    if (!a || !a->blob) {
        if (saved) AtelSetCurrentCtrl(saved);
        send_error(id, "invalid controller or worker");
        return;
    }
    ActorBind *bind = AtelGetSlotBind(a, a->slotIdx);
    u32 codeBytes = 0;
    get_pc_offset(a, bind, &codeBytes);
    u8 *codeBase = (u8 *)a->blob + a->blob->codeOffset;

    FILE *f = fopen(path, "rb");
    if (!f) {
        AtelSetCurrentCtrl(saved);
        send_error(id, "cannot open script file");
        return;
    }
    size_t got = fread(codeBase, 1, codeBytes, f);
    fclose(f);
    AtelSetCurrentCtrl(saved);

    StrBuf sb;
    sb_init(&sb, 256);
    start_reply(&sb, id, 1);
    sb_appendf(&sb, ",\"mode\":\"bytecode_hotreload\",\"ctrl\":%d,\"bytes_loaded\":%u,\"capacity\":%u}",
               ctrlId, (unsigned)got, codeBytes);
    send_line(sb.data);
    sb_free(&sb);
}

static void cmd_patch_const(long id, int ctrlId, int workerId, const char *kind, u32 index, double val)
{
    EvGameState *saved = NULL;
    Actor *a = safe_get_actor(ctrlId, workerId, &saved);
    if (!a || !a->blob || !a->hdr) {
        if (saved) AtelSetCurrentCtrl(saved);
        send_error(id, "invalid controller or worker");
        return;
    }

    StrBuf sb;
    sb_init(&sb, 256);
    if (!strcmp(kind, "float")) {
        if (!a->hdr->floatConstantsOffset || index >= a->hdr->floatConstantCount) {
            AtelSetCurrentCtrl(saved);
            sb_free(&sb);
            send_error(id, "float constant index out of range");
            return;
        }
        float *tbl = (float *)((u8 *)a->blob + a->hdr->floatConstantsOffset);
        float oldv = tbl[index];
        tbl[index] = (float)val;
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"kind\":\"float\",\"index\":%u,\"old_value\":", index);
        sb_append_float(&sb, oldv);
        sb_appendf(&sb, ",\"value\":");
        sb_append_float(&sb, tbl[index]);
        sb_appendf(&sb, "}");
    } else {
        if (!a->hdr->intConstantsOffset || index >= a->hdr->intConstantCount) {
            AtelSetCurrentCtrl(saved);
            sb_free(&sb);
            send_error(id, "int constant index out of range");
            return;
        }
        int *tbl = (int *)((u8 *)a->blob + a->hdr->intConstantsOffset);
        int oldv = tbl[index];
        tbl[index] = (int)(long long)val;
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"kind\":\"int\",\"index\":%u,\"old_value\":%d,\"value\":%d}",
                   index, oldv, tbl[index]);
    }
    AtelSetCurrentCtrl(saved);
    send_line(sb.data);
    sb_free(&sb);
}

/* ---- command dispatch ---- */

static void handle_line(char *line)
{
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    if (!*line) {
        return;
    }

    char cmd[64] = {0};
    long id = -1;
    int isJson = (line[0] == '{');

    if (isJson) {
        json_get_int(line, "id", &id);
        if (!json_get_string(line, "cmd", cmd, sizeof(cmd))) {
            send_error(id, "missing cmd");
            return;
        }
    } else {
        /* Plain-text convenience mode (e.g. nc / telnet) */
        sscanf(line, "%63s", cmd);
    }

    if (!strcmp(cmd, "status")) {
        cmd_status(id);
    } else if (!strcmp(cmd, "workers")) {
        long ctrl = -1;
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
        } else {
            sscanf(line, "%*s %ld", &ctrl);
        }
        cmd_workers(id, (int)ctrl);
    } else if (!strcmp(cmd, "disasm")) {
        long ctrl = 0, worker = 0, count = 16, pc = -1;
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "count", &count);
            json_get_int(line, "pc", &pc);
        } else {
            sscanf(line, "%*s %ld %ld %ld", &worker, &count, &ctrl);
        }
        cmd_disasm(id, (int)ctrl, (int)worker, (int)count, (int)pc);
    } else if (!strcmp(cmd, "regs")) {
        long ctrl = 0, worker = 0;
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
        } else {
            sscanf(line, "%*s %ld %ld", &worker, &ctrl);
        }
        cmd_regs(id, (int)ctrl, (int)worker);
    } else if (!strcmp(cmd, "vars")) {
        char bank[32] = "save";
        long start = 0, count = 64, ctrl = 0, worker = 0, width = 1;
        if (isJson) {
            json_get_string(line, "bank", bank, sizeof(bank));
            json_get_int(line, "start", &start);
            json_get_int(line, "count", &count);
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "width", &width);
        } else {
            sscanf(line, "%*s %31s %ld %ld %ld", bank, &start, &count, &width);
        }
        cmd_vars(id, bank, (int)ctrl, (int)worker, (int)start, (int)count, (int)width);
    } else if (!strcmp(cmd, "setvar")) {
        char bank[32] = "save";
        long index = -1, value = 0, ctrl = 0, worker = 0, width = 1;
        if (isJson) {
            json_get_string(line, "bank", bank, sizeof(bank));
            json_get_int(line, "index", &index);
            json_get_int(line, "value", &value);
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "width", &width);
        } else {
            sscanf(line, "%*s %31s %ld %ld %ld", bank, &index, &value, &width);
        }
        cmd_setvar(id, bank, (int)ctrl, (int)worker, (int)index, value, (int)width);
    } else if (!strcmp(cmd, "pause")) {
        if (!s_paused) {
            s_pauseRequested = 1;
        }
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"paused\":%s}", s_paused ? "true" : "false");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "continue") || !strcmp(cmd, "cont") || !strcmp(cmd, "c")) {
        s_paused = 0;
        s_pauseRequested = 0;
        s_stepOpcodes = 0;
        s_stepFrames = 0;
        s_pauseReason = "none";
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"paused\":false}");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "step") || !strcmp(cmd, "s")) {
        long count = 1;
        if (isJson) {
            json_get_int(line, "count", &count);
        } else {
            sscanf(line, "%*s %ld", &count);
        }
        if (count < 1) {
            count = 1;
        }
        s_stepOpcodes = (int)count;
        s_stepFrames = 0;
        s_pauseRequested = 0;
        s_paused = 0;
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"stepping\":%ld}", count);
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "step_frame") || !strcmp(cmd, "sf")) {
        long count = 1;
        if (isJson) {
            json_get_int(line, "count", &count);
        } else {
            sscanf(line, "%*s %ld", &count);
        }
        if (count < 1) {
            count = 1;
        }
        s_stepFrames = (int)count;
        s_stepOpcodes = 0;
        s_pauseRequested = 0;
        s_paused = 0;
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"stepping_frames\":%ld}", count);
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "bp_add")) {
        char kind[32] = "pc";
        long value = 0, worker = -1, ctrl = -1, eventId = -1;
        if (isJson) {
            json_get_string(line, "kind", kind, sizeof(kind));
            json_get_int(line, "value", &value);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "event", &eventId);
        } else {
            sscanf(line, "%*s %31s %li %ld %ld %ld", kind, &value, &worker, &ctrl, &eventId);
        }
        cmd_bp_add(id, kind, (u32)value, (int)worker, (int)ctrl, (int)eventId);
    } else if (!strcmp(cmd, "bp_del")) {
        long bpId = -1;
        char allStr[16] = {0};
        int all = 0;
        if (isJson) {
            if (json_get_string(line, "bp_id", allStr, sizeof(allStr)) && !strcmp(allStr, "all")) {
                all = 1;
            } else if (!json_get_int(line, "bp_id", &bpId)) {
                if (json_get_string(line, "id", allStr, sizeof(allStr)) && !strcmp(allStr, "all")) {
                    all = 1;
                } else {
                    json_get_int(line, "id", &bpId);
                }
            }
        } else {
            if (sscanf(line, "%*s %15s", allStr) == 1 && !strcmp(allStr, "all")) {
                all = 1;
            } else {
                bpId = strtol(allStr, NULL, 0);
            }
        }
        cmd_bp_del(id, (int)bpId, all);
    } else if (!strcmp(cmd, "bp_list")) {
        cmd_bp_list(id);
    } else if (!strcmp(cmd, "watch_add") || !strcmp(cmd, "watch")) {
        char bank[24] = "save";
        long ctrl = 0, worker = 0, offset = 0, width = 2;
        if (isJson) {
            json_get_string(line, "bank", bank, sizeof(bank));
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "offset", &offset);
            json_get_int(line, "width", &width);
        } else {
            sscanf(line, "%*s %23s %li %ld %ld %ld", bank, &offset, &width, &ctrl, &worker);
        }
        cmd_watch_add(id, bank, (int)ctrl, (int)worker, (u32)offset, (int)width);
    } else if (!strcmp(cmd, "watch_del") || !strcmp(cmd, "unwatch")) {
        long watchId = -1;
        char allStr[16] = {0};
        int all = 0;
        if (isJson) {
            if (json_get_string(line, "watch_id", allStr, sizeof(allStr)) && !strcmp(allStr, "all")) {
                all = 1;
            } else {
                json_get_int(line, "watch_id", &watchId);
            }
        } else {
            if (sscanf(line, "%*s %15s", allStr) == 1 && !strcmp(allStr, "all")) {
                all = 1;
            } else {
                watchId = strtol(allStr, NULL, 0);
            }
        }
        cmd_watch_del(id, (int)watchId, all);
    } else if (!strcmp(cmd, "watch_list") || !strcmp(cmd, "watches")) {
        cmd_watch_list(id);
    } else if (!strcmp(cmd, "patch")) {
        long ctrl = 0, worker = 0, offset = 0;
        char hex[512] = {0};
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_int(line, "offset", &offset);
            json_get_string(line, "bytes", hex, sizeof(hex));
        } else {
            sscanf(line, "%*s %ld %li %511s", &ctrl, &offset, hex);
        }
        cmd_patch(id, (int)ctrl, (int)worker, (u32)offset, hex);
    } else if (!strcmp(cmd, "reload")) {
        long ctrl = 0, worker = 0;
        char path[512] = {0};
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_string(line, "path", path, sizeof(path));
        } else {
            sscanf(line, "%*s %511s", path);
        }
        cmd_reload(id, (int)ctrl, (int)worker, path);
    } else if (!strcmp(cmd, "patch_const")) {
        long ctrl = 0, worker = 0, index = 0;
        char kind[16] = "float";
        char valStr[64] = {0};
        double val = 0.0;
        if (isJson) {
            json_get_int(line, "ctrl", &ctrl);
            json_get_int(line, "worker", &worker);
            json_get_string(line, "kind", kind, sizeof(kind));
            json_get_int(line, "index", &index);
            const char *vp = strstr(line, "\"value\"");
            if (vp) {
                vp = strchr(vp, ':');
                if (vp) val = strtod(vp + 1, NULL);
            }
        } else {
            sscanf(line, "%*s %15s %li %63s %ld %ld", kind, &index, valStr, &ctrl, &worker);
            val = strtod(valStr, NULL);
        }
        cmd_patch_const(id, (int)ctrl, (int)worker, kind, (u32)index, val);
    } else if (!strcmp(cmd, "trace")) {
        long en = 0;
        char mode[16] = {0};
        if (isJson) {
            if (!json_get_int(line, "enabled", &en) && json_get_string(line, "mode", mode, sizeof(mode))) {
                en = (!strcmp(mode, "on") || !strcmp(mode, "1"));
            }
        } else {
            if (sscanf(line, "%*s %15s", mode) == 1) {
                en = (!strcmp(mode, "on") || !strcmp(mode, "1"));
            }
        }
        s_trace = en ? 1 : 0;
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"trace\":%s}", s_trace ? "true" : "false");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "jump")) {
        long eventId = -1, entry = 0;
        if (isJson) {
            json_get_int(line, "event_id", &eventId);
            json_get_int(line, "entry", &entry);
        } else {
            sscanf(line, "%*s %ld %ld", &eventId, &entry);
        }
        if (eventId < 0 || eventId >= 65536) {
            send_error(id, "invalid event_id");
            return;
        }
        s_pendingJump = 1;
        s_pendingJumpEvent = (int)eventId;
        s_pendingJumpEntry = (int)entry;
        /* Automatically resume if paused so the jump takes effect */
        s_paused = 0;
        s_pauseRequested = 0;
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"event_id\":%ld,\"entry\":%ld,\"queued\":true}", eventId, entry);
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "quicksave")) {
        ffxQuickSaveRequest();
        StrBuf sb;
        sb_init(&sb, 64);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, "}");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "quickload")) {
        ffxQuickLoadRequest();
        StrBuf sb;
        sb_init(&sb, 64);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, "}");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "savesphere")) {
        ffxSaveSphereRequest();
        StrBuf sb;
        sb_init(&sb, 64);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, "}");
        send_line(sb.data);
        sb_free(&sb);
    } else if (!strcmp(cmd, "stop_game")) {
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"stopping\":true}");
        send_line(sb.data);
        sb_free(&sb);
        ffxStop("debugger stop_game");
    } else if (!strcmp(cmd, "quit") || !strcmp(cmd, "detach")) {
        StrBuf sb;
        sb_init(&sb, 128);
        start_reply(&sb, id, 1);
        sb_appendf(&sb, ",\"detached\":true}");
        send_line(sb.data);
        sb_free(&sb);
        close_client();
    } else {
        send_error(id, "unknown command");
    }
}

/* ---- non-blocking poll & pause wait loop ---- */

static void poll_network(int waitMs)
{
    accept_if_ready();
    if (s_clientSock == DBG_INVALID_SOCK) {
        if (waitMs > 0 && s_listenSock != DBG_INVALID_SOCK
#ifndef _WIN32
            && s_listenSock < FD_SETSIZE
#endif
        ) {
            fd_set rfds;
            struct timeval tv;
            FD_ZERO(&rfds);
            FD_SET(s_listenSock, &rfds);
            tv.tv_sec = waitMs / 1000;
            tv.tv_usec = (waitMs % 1000) * 1000;
            select((int)s_listenSock + 1, &rfds, NULL, NULL, &tv);
            accept_if_ready();
        }
        return;
    }

    if (waitMs > 0
#ifndef _WIN32
        && s_clientSock < FD_SETSIZE
#endif
    ) {
        fd_set rfds;
        struct timeval tv;
        FD_ZERO(&rfds);
        FD_SET(s_clientSock, &rfds);
        dbg_sock_t maxfd = s_clientSock;
        if (s_listenSock != DBG_INVALID_SOCK
#ifndef _WIN32
            && s_listenSock < FD_SETSIZE
#endif
        ) {
            FD_SET(s_listenSock, &rfds);
            if (s_listenSock > maxfd) {
                maxfd = s_listenSock;
            }
        }
        tv.tv_sec = waitMs / 1000;
        tv.tv_usec = (waitMs % 1000) * 1000;
        select((int)maxfd + 1, &rfds, NULL, NULL, &tv);
        accept_if_ready();
    }

    for (;;) {
        if (s_clientSock == DBG_INVALID_SOCK) {
            break;
        }
        if (s_rxLen + 1 >= DBG_RX_CAP) {
            s_rxLen = 0; /* drop overlong line */
        }
        int n = (int)recv(s_clientSock, s_rxBuf + s_rxLen, (int)(DBG_RX_CAP - 1 - s_rxLen), 0);
        if (n > 0) {
            s_rxLen += (size_t)n;
            s_rxBuf[s_rxLen] = '\0';
            char *start = s_rxBuf;
            char *nl;
            while ((nl = strchr(start, '\n')) != NULL) {
                *nl = '\0';
                if (nl > start && nl[-1] == '\r') {
                    nl[-1] = '\0';
                }
                handle_line(start);
                start = nl + 1;
                if (s_clientSock == DBG_INVALID_SOCK) {
                    return;
                }
            }
            size_t rem = (size_t)(s_rxBuf + s_rxLen - start);
            if (rem > 0 && start != s_rxBuf) {
                memmove(s_rxBuf, start, rem);
            }
            s_rxLen = rem;
            s_rxBuf[s_rxLen] = '\0';
        } else if (n == 0) {
            close_client();
            break;
        } else {
            if (!dbg_would_block()) {
                close_client();
            }
            break;
        }
    }
}

static void enter_pause_loop(const char *reason, int bpId)
{
    int prevFfxPaused = ffxPaused;
    s_paused = 1;
    s_pauseRequested = 0;
    s_pauseReason = reason;
    ffxPaused = 1;

    send_eventf("{\"event\":\"paused\",\"reason\":\"%s\",\"vsync\":%u,"
                "\"ctrl\":%d,\"worker\":%d,\"pc\":%d,\"op\":%d,\"arg\":%d,\"bp_id\":%d}",
                reason, ffxVsyncCount, s_curCtrl, s_curWorker, s_curPc, s_curOp, s_curArg, bpId);

    while (s_paused && ffxAtelDbgActive) {
        poll_network(5);
    }

    ffxPaused = prevFfxPaused;
}

/* ---- public hooks ---- */

int ffxAtelDbgInit(int port)
{
    if (port <= 0 || port > 65535) {
        port = 19999;
    }
    s_port = port;

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        ffxLog("atel_dbg: WSAStartup failed");
        return -1;
    }
#endif

    dbg_sock_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == DBG_INVALID_SOCK) {
        ffxLog("atel_dbg: socket() failed");
        return -1;
    }

    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u16)port);

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ffxLog("atel_dbg: bind(127.0.0.1:%d) failed", port);
        dbg_close_sock(sock);
        return -1;
    }
    if (listen(sock, 2) != 0) {
        ffxLog("atel_dbg: listen() failed");
        dbg_close_sock(sock);
        return -1;
    }

    dbg_set_nonblock(sock);
    s_listenSock = sock;
    ffxAtelDbgActive = 1;
    ffxLog("atel_dbg: listening on 127.0.0.1:%d", port);
    return 0;
}

void ffxAtelDbgShutdown(void)
{
    if (!ffxAtelDbgActive) {
        return;
    }
    ffxAtelDbgActive = 0;
    close_client();
    if (s_listenSock != DBG_INVALID_SOCK) {
        dbg_close_sock(s_listenSock);
        s_listenSock = DBG_INVALID_SOCK;
    }
#ifdef _WIN32
    WSACleanup();
#endif
}

static int check_watchpoints(void)
{
    if (s_watchCount == 0) {
        return 0;
    }
    for (int i = 0; i < DBG_MAX_WATCHES; i++) {
        DbgWatchpoint *w = &s_watches[i];
        if (!w->enabled) {
            continue;
        }
        s64 cur = 0;
        if (!read_watch_val(w, &cur)) {
            continue;
        }
        if (!w->hasLast) {
            w->lastVal = cur;
            w->hasLast = 1;
            continue;
        }
        if (cur != w->lastVal) {
            s64 oldVal = w->lastVal;
            w->lastVal = cur;
            w->hits++;
            send_eventf("{\"event\":\"watchpoint\",\"watch_id\":%d,\"bank\":\"%s\","
                        "\"offset\":%u,\"width\":%d,\"old\":%lld,\"new\":%lld,"
                        "\"vsync\":%u,\"ctrl\":%d,\"worker\":%d,\"pc\":%d}",
                        w->id, w->bank, w->offset, w->width,
                        (long long)oldVal, (long long)cur,
                        ffxVsyncCount, s_curCtrl, s_curWorker, s_curPc);
            enter_pause_loop("watchpoint", w->id);
            return 1;
        }
    }
    return 0;
}

void ffxAtelDbgVsync(void)
{
    if (!ffxAtelDbgActive) {
        return;
    }

    /* Execute queued event jump safely on the game thread, once the effect of the present event is gone: the game stops otherwise */
    if (s_pendingJump && MsEventEffectGetStat() == EFFECT_STATE_IDLE) {
        int ev = s_pendingJumpEvent;
        int ent = s_pendingJumpEntry;
        s_pendingJump = 0;
        AtelSetEventJumpNoFade(ev, ent);
        ffxLog("atel_dbg: jumping to event %d (entry %d)", ev, ent);
    }

    /* Emit event/map change trace notifications */
    if (s_trace && s_clientSock != DBG_INVALID_SOCK) {
        SaveData *save = TkGetSaveEventAddress();
        if (save) {
            int ev = (int)save->location.eventId;
            int mp = (int)save->location.map;
            if (ev != s_lastEventId || mp != s_lastMapId) {
                s_lastEventId = ev;
                s_lastMapId = mp;
                send_eventf("{\"event\":\"trace\",\"kind\":\"event\",\"vsync\":%u,\"event_id\":%d,\"map_id\":%d}",
                            ffxVsyncCount, ev, mp);
            }
        }
    }

    poll_network(0);

    if (s_watchCount > 0) {
        s_curCtrl = -1;
        s_curWorker = -1;
        s_curPc = -1;
        s_curOp = -1;
        s_curArg = -1;
        if (check_watchpoints()) {
            return;
        }
    }

    for (int i = 0; i < DBG_MAX_BPS; i++) {
        DbgBreakpoint *bp = &s_bps[i];
        if (!bp->enabled || bp->kind != BP_VSYNC || bp->value != ffxVsyncCount) {
            continue;
        }
        bp->hits++;
        s_curCtrl = -1;
        s_curWorker = -1;
        s_curPc = -1;
        s_curOp = -1;
        s_curArg = -1;
        enter_pause_loop("breakpoint", bp->id);
        return;
    }

    if (s_stepFrames > 0) {
        if (--s_stepFrames == 0) {
            s_curCtrl = -1;
            s_curWorker = -1;
            s_curPc = -1;
            s_curOp = -1;
            s_curArg = -1;
            enter_pause_loop("step_frame", 0);
        }
    } else if (s_pauseRequested) {
        s_curCtrl = -1;
        s_curWorker = -1;
        s_curPc = -1;
        s_curOp = -1;
        s_curArg = -1;
        enter_pause_loop("pause", 0);
    }
}

void ffxAtelDbgBeforeOp(Actor *a, ActorBind *bind, unsigned int op, unsigned int arg)
{
    if (!ffxAtelDbgActive || !a || !bind) {
        return;
    }

    int ctrlId = g_AtelCurCtrlWork ? (int)g_AtelCurCtrlWork->controllerId : 0;
    int workerId = (int)a->id;
    int pcOff = get_pc_offset(a, bind, NULL);
    int isNativeInvoke = ((op == 0x35 || op == 0x58) && bind->externalState == 0);

    s_inOp = 1;
    s_curCtrl = ctrlId;
    s_curWorker = workerId;
    s_curPc = pcOff;
    s_curOp = (int)op;
    s_curArg = (int)arg;

    /* Live trace of native calls */
    if (s_trace && isNativeInvoke && s_clientSock != DBG_INVALID_SOCK) {
        send_eventf("{\"event\":\"trace\",\"kind\":\"native\",\"vsync\":%u,"
                    "\"ctrl\":%d,\"worker\":%d,\"pc\":%d,\"op\":%u,\"func\":%u}",
                    ffxVsyncCount, ctrlId, workerId, pcOff, op, arg);
    }

    /* Single-opcode step completion */
    if (s_stepOpcodes > 0) {
        if (--s_stepOpcodes == 0) {
            enter_pause_loop("step", 0);
            s_inOp = 0;
            return;
        }
    }

    /* Explicit pause request */
    if (s_pauseRequested) {
        enter_pause_loop("pause", 0);
        s_inOp = 0;
        return;
    }

    /* Check variable / memory watchpoints */
    if (s_watchCount > 0 && check_watchpoints()) {
        s_inOp = 0;
        return;
    }

    /* Check breakpoints */
    SaveData *save = TkGetSaveEventAddress();
    int curEvent = save ? (int)save->location.eventId : -1;

    for (int i = 0; i < DBG_MAX_BPS; i++) {
        DbgBreakpoint *bp = &s_bps[i];
        if (bp->kind == BP_NONE || !bp->enabled) {
            continue;
        }
        if (bp->ctrl >= 0 && bp->ctrl != ctrlId) {
            continue;
        }
        if (bp->worker >= 0 && bp->worker != workerId) {
            continue;
        }
        if (bp->eventId >= 0 && bp->eventId != curEvent) {
            continue;
        }
        int matched = 0;
        if (bp->kind == BP_PC && pcOff >= 0 && (u32)pcOff == bp->value) {
            matched = 1;
        } else if (bp->kind == BP_NATIVE && isNativeInvoke && arg == bp->value) {
            matched = 1;
        }
        if (matched) {
            bp->hits++;
            enter_pause_loop("breakpoint", bp->id);
            break;
        }
    }

    s_inOp = 0;
}
