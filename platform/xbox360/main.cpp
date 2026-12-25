// KixCube360 - community fork of HarissaCube for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#include <xtl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <malloc.h>

#include <string>
#include <vector>
#include <algorithm>
#include <ppcintrinsics.h>

#include "../../core/common/cx_types.h"
#include "../../core/common/cx_endian.h"
#include "../../core/common/cx_log.h"
#include "../../core/common/cx_version.h"
#include "../../core/common/cx_fenv.h"
#include "../../core/system/cx_hle_thp.h"
#include "../../core/jit/cx_recomp.h"
#include "../../core/system/cx_profile.h"
#include "../../core/jit/cx_ppc_emit.h"
#include "../../core/disc/cx_disc.h"
#include "../../core/disc/cx_file.h"
#include "../../core/disc/cx_gc_disc.h"
#include "../../core/disc/cx_game_names.h"
#include "../../core/disc/cx_wii_disc.h"
#include "../../core/wii/cx_wii.h"
#include "../../core/file/cx_zip.h"
#include "../../core/hw/cx_hw.h"
#include "../../core/hw/cx_dvd_model.h"
#include "../../core/hw/cx_padscript.h"
#include "../../core/system/cx_state.h"
#include "../../core/system/cx_core2.h"
#include "../../core/system/cx_split.h"
#include "../../core/jit/cx_jit.h"
#include "../../core/jit/cx_jit_internal.h"
#include "../../core/jit/cx_jit_bench.h"
#include "../../third_party/zlib/zlib.h"
#include "xb_config.h"
#include "xb_gx.h"
#include "../../core/gx/cx_gx.h"
#include "../../core/gx/cx_gx_dff.h"
#include "../../core/common/cx_mem.h"
#include "xb_lang.h"
#include "xb_menu.h"
#include "xb_shader_store.h"
#include "xb_ui.h"
#include "xb_audio.h"
#include "xb_art.h"

extern "C" VOID NTAPI KeSweepIcacheRange(PVOID Address, SIZE_T Size);

#define JIT_BYTES (32u * 1024u * 1024u)
#pragma section(".jitc", read, write, execute)
__declspec(allocate(".jitc")) static unsigned int s_jitMem[JIT_BYTES / 4] = { 1 };
#define VTXJIT_BYTES (1024u * 1024u)
#pragma section(".jitv", read, write, execute)
__declspec(allocate(".jitv")) static unsigned int s_vtxMem[VTXJIT_BYTES / 4] = { 1 };
static int s_vtxJit = 1;
#define CORE2_BYTES (4u * 1024u * 1024u)
#define SPLIT_BYTES (24u * 1024u * 1024u)
#pragma section(".jitb", read, write, execute)
__declspec(allocate(".jitb")) static unsigned int s_core2Mem[SPLIT_BYTES / 4] = { 1 };

static void FlushIcache(void *p, u32 size)
{
    u32 i;
    for (i = 0; i < size; i += 128)
        __dcbst((int)i, p);
    __sync();
    KeSweepIcacheRange(p, size);
    __emit(0x4C00012C);
}

typedef u32 (*JitFn)(u32 a);

static __declspec(noinline) void NiOn(void) { __emit(0xFFA0004C); }
static __declspec(noinline) void NiOff(void) { __emit(0xFFA0008C); }

static void NiProbe(void)
{
    volatile double dTiny = 1e-300, dSmall = 1e-15, dOne = 1.0;
    volatile float fTiny = 1e-30f, fSmall = 1e-10f, fOne = 1.0f;
    volatile u64 denBits = 1;
    volatile double dOut, dIn, dIn2;
    volatile float fOut, fMadd;
    double den;
    memcpy(&den, (const void *)&denBits, 8);
    NiOn();
    dOut = dTiny * dSmall;
    fOut = fTiny * fSmall;
    fMadd = fTiny * fSmall + 0.0f;
    dIn = den * dOne;
    dIn2 = den + 0.0;
    NiOff();
    CX_INFO("[main] host FPSCR.NI: double result %s, single result %s, fmadds %s, denormal input *1 %s, +0 %s",
            dOut == 0.0 ? "flushed" : "kept", fOut == 0.0f ? "flushed" : "kept", fMadd == 0.0f ? "flushed" : "kept",
            dIn == 0.0 ? "flushed" : "kept", dIn2 == 0.0 ? "flushed" : "kept");
    (void)fOne;
}

static int JitSelfTest(char *report, size_t size)
{
    CxPpcCode c;
    u32 r1, r2;
    JitFn fn = (JitFn)(void *)s_jitMem;
    c.buf = s_jitMem; c.pos = 0; c.cap = 64; c.overflow = 0;
    ppc_mulli(&c, 3, 3, 3);
    ppc_addi(&c, 3, 3, 42);
    ppc_blr(&c);
    FlushIcache(s_jitMem, c.pos * 4);
    r1 = fn(5);
    c.pos = 0;
    ppc_mulli(&c, 3, 3, 3);
    ppc_addi(&c, 3, 3, 43);
    ppc_blr(&c);
    FlushIcache(s_jitMem, c.pos * 4);
    r2 = fn(5);
    _snprintf(report, size, "generated code: %u then %u (expected 57 then 58)", r1, r2);
    report[size - 1] = 0;
    return r1 == 57 && r2 == 58;
}

static FILE *s_log;
static const char *s_logDrive = "game";
static char s_logPath[64];
static int s_logMode;
static int s_logForced = -1;
static CRITICAL_SECTION s_logLock, s_logFileLock;
static std::string s_logBuf;
static HANDLE s_logThread;
static volatile LONG s_logQuit;
static volatile LONG s_logMs = 500;

static void LogFlush(void)
{
    std::string out;
    if (!s_log) return;
    EnterCriticalSection(&s_logFileLock);
    EnterCriticalSection(&s_logLock);
    out.swap(s_logBuf);
    LeaveCriticalSection(&s_logLock);
    if (!out.empty() && s_log)
    {
        fwrite(out.data(), 1, out.size(), s_log);
        fflush(s_log);
    }
    LeaveCriticalSection(&s_logFileLock);
}

static DWORD WINAPI LogThread(LPVOID)
{
    while (!s_logQuit)
    {
        Sleep((DWORD)s_logMs);
        LogFlush();
    }
    return 0;
}

static void file_sink(int level, const char *line)
{
    if (!s_log) return;
    EnterCriticalSection(&s_logLock);
    s_logBuf += line;
    s_logBuf += '\n';
    LeaveCriticalSection(&s_logLock);
    if (level <= CX_LOG_WARN || !s_logThread) LogFlush();
}

static void LogStart(void)
{
    InitializeCriticalSection(&s_logLock);
    InitializeCriticalSection(&s_logFileLock);
    if (GetFileAttributesA("game:\\harissacube.ini") == 0xFFFFFFFFu &&
        GetFileAttributesA("game:\\cubex.ini") != 0xFFFFFFFFu)
        MoveFileA("game:\\cubex.ini", "game:\\harissacube.ini");
    strcpy(s_logPath, "game:\\harissacube.log");
    s_log = fopen(s_logPath, "w");
    if (!s_log)
    {
        strcpy(s_logPath, "cache:\\harissacube.log");
        s_log = fopen(s_logPath, "w");
        s_logDrive = "cache";
    }
    cx_log_set_sink(file_sink);
    s_logThread = CreateThread(NULL, 64 * 1024, LogThread, NULL, CREATE_SUSPENDED, NULL);
    if (s_logThread)
    {
        XSetThreadProcessor(s_logThread, 5);
        SetThreadPriority(s_logThread, THREAD_PRIORITY_BELOW_NORMAL);
        ResumeThread(s_logThread);
    }
}

static void LogSetMode(int mode)
{
    if (s_logForced >= 0) mode = s_logForced;
    if (mode < 0 || mode > 2 || mode == s_logMode) return;
    if (mode == 2)
    {
        CX_INFO("[main] log off (settings)");
        cx_log_set_level(-1);
        LogFlush();
        EnterCriticalSection(&s_logFileLock);
        if (s_log) fclose(s_log);
        s_log = NULL;
        LeaveCriticalSection(&s_logFileLock);
        DeleteFileA(s_logPath);
    }
    else
    {
        if (!s_log)
        {
            EnterCriticalSection(&s_logFileLock);
            s_log = fopen(s_logPath, "w");
            LeaveCriticalSection(&s_logFileLock);
        }
        cx_log_set_level(CX_LOG_INFO);
        CX_INFO("[main] KixCube360 %s, log: %s (settings)", CX_VERSION_STRING, mode == 1 ? "errors and warnings only from here" : "full");
        if (mode == 1) cx_log_set_level(CX_LOG_WARN);
    }
    s_logMode = mode;
}

static void LogStop(void)
{
    if (s_logThread)
    {
        s_logQuit = 1;
        WaitForSingleObject(s_logThread, INFINITE);
        CloseHandle(s_logThread);
        s_logThread = NULL;
    }
    LogFlush();
    if (s_log) fclose(s_log);
    s_log = NULL;
}

static u32 ZipFileRead(void *user, u64 offset, void *buf, u32 len)
{
    CxFile *f = (CxFile *)user;
    u64 size = cx_file_size(f);
    if (offset >= size) return 0;
    if (len > size - offset) len = (u32)(size - offset);
    return cx_file_read(f, offset, buf, len) ? 0 : len;
}

static u64 ZIP_PIECE = 0xFFFF0000ull;

static int IsWbfsName(const char *name)
{
    size_t n = strlen(name);
    return n > 5 && !_stricmp(name + n - 5, ".wbfs");
}

static void PieceName(const char *base, int i, char *out, size_t size)
{
    size_t n = strlen(base);
    _snprintf(out, size, "%s", base);
    out[size - 1] = 0;
    if (!i) return;
    if (IsWbfsName(base) && n < size)
        out[n - 1] = (char)('0' + i);
    else
    {
        _snprintf(out, size, "%s.%d", base, i);
        out[size - 1] = 0;
    }
}

static void FatxName(const char *in, char *out, size_t size, size_t reserve)
{
    cx_fatx_name(in, out, size, reserve);
}

static int DiscPlatform(const u8 *b, u32 n);

static int ZipDisc(const char *zipPath, CxZipEntry *e, char *outName, size_t outSize, int *plat = NULL)
{
    CxZipReader r;
    CxFile *f = cx_file_open(zipPath);
    int ok;
    if (!f) return -1;
    r.user = f;
    r.size = cx_file_size(f);
    r.read = ZipFileRead;
    ok = cx_zip_find_disc(&r, e);
    if (!ok && plat)
    {
        u8 head[0x60];
        u32 len = e->size < sizeof(head) ? (u32)e->size : (u32)sizeof(head);
        *plat = cx_zip_extract(&r, e, head, len) ? 0 : DiscPlatform(head, len);
    }
    cx_file_close(f);
    if (ok) return -1;
    FatxName(e->name, outName, outSize, e->size > ZIP_PIECE && !IsWbfsName(e->name) ? 2 : 0);
    return 0;
}

struct ZipExtract
{
    FILE *out;
    int piece;
    u64 pieceBytes;
    char tmpBase[128];
    IDirect3DDevice9 *dev;
    const char *title;
    DWORD lastDraw;
    UiInput in;
    int cancelled;
};

static int ZipWrite(void *user, const u8 *p, u32 n)
{
    ZipExtract *x = (ZipExtract *)user;
    while (n)
    {
        u32 k;
        if (x->pieceBytes == ZIP_PIECE)
        {
            char name[140];
            int bad = fclose(x->out);
            x->out = NULL;
            if (bad) return -1;
            PieceName(x->tmpBase, x->piece, name, sizeof(name));
            x->out = fopen(name, "wb");
            if (!x->out) return -1;
            x->piece++;
            x->pieceBytes = 0;
        }
        k = ZIP_PIECE - x->pieceBytes < n ? (u32)(ZIP_PIECE - x->pieceBytes) : n;
        if (fwrite(p, 1, k, x->out) != k) return -1;
        x->pieceBytes += k;
        p += k;
        n -= k;
    }
    return 0;
}

static int ZipProgress(void *user, u64 done, u64 total)
{
    ZipExtract *x = (ZipExtract *)user;
    DWORD now = GetTickCount();
    char line[96];
    float f = total ? (float)done / (float)total : 0.0f;
    if (now - x->lastDraw < 100 && done != total) return 0;
    x->lastDraw = now;
    if (UiInputPoll(&x->in) & XINPUT_GAMEPAD_B) x->cancelled = 1;
    x->dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
    UiBegin(x->dev);
    UiBackdrop();
    UiBrand(UI_SAFE_X, 72, 34);
    UiPanel(UI_SAFE_X, 260, UI_WIDTH - 2 * UI_SAFE_X, 200, 18);
    UiText(UI_BOLD, 26, UI_WIDTH / 2.0f, 310, UI_COL_TEXT, x->title, UI_CENTER);
    UiRoundRect(UI_SAFE_X + 60, 360, UI_WIDTH - 2 * UI_SAFE_X - 120, 18, 9, UI_COL_DIM, UI_COL_DIM);
    UiRoundRect(UI_SAFE_X + 60, 360, (UI_WIDTH - 2 * UI_SAFE_X - 120) * f, 18, 9, UI_COL_SELECT, UI_COL_SELECT);
    _snprintf(line, sizeof(line), Tr(T_UNZIPPING), (int)(done >> 20), (int)(total >> 20));
    line[sizeof(line) - 1] = 0;
    UiText(UI_REGULAR, 20, UI_WIDTH / 2.0f, 410, UI_COL_TEXT2, line, UI_CENTER);
    {
        const char *label = strchr(Tr(T_FOOT_CANCEL), ':');
        _snprintf(line, sizeof(line), "B:%s", label ? label + 1 : "Cancel");
        line[sizeof(line) - 1] = 0;
        UiScreenFooter(line);
    }
    UiEnd();
    x->dev->Present(NULL, NULL, NULL, NULL);
    return x->cancelled;
}

static int ExtractZipGame(IDirect3DDevice9 *dev, const char *zipFile, const char *outName, const char *title)
{
    char zipPath[128], outPath[128], a[140], b[140];
    CxZipEntry e;
    char name[64];
    CxZipReader r;
    ZipExtract x;
    CxFile *f;
    int ok, i;
    _snprintf(zipPath, sizeof(zipPath), "game:\\games\\%s", zipFile);
    _snprintf(outPath, sizeof(outPath), "game:\\games\\%s", outName);
    zipPath[sizeof(zipPath) - 1] = outPath[sizeof(outPath) - 1] = 0;
    if (ZipDisc(zipPath, &e, name, sizeof(name))) return -1;
    f = cx_file_open(zipPath);
    if (!f) return -1;
    memset(&x, 0, sizeof(x));
    _snprintf(x.tmpBase, sizeof(x.tmpBase), "game:\\games\\hc_unzip%s", IsWbfsName(outName) ? ".wbfs" : ".tmp");
    x.tmpBase[sizeof(x.tmpBase) - 1] = 0;
    x.out = fopen(x.tmpBase, "wb");
    if (!x.out)
    {
        cx_file_close(f);
        CX_ERROR("[zip] cannot write %s", x.tmpBase);
        return -1;
    }
    x.piece = 1;
    x.dev = dev;
    x.title = title;
    UiInputInit(&x.in);
    r.user = f;
    r.size = cx_file_size(f);
    r.read = ZipFileRead;
    CX_INFO("[zip] extracting %s from %s (%u MB)", e.name, zipFile, (u32)(e.size >> 20));
    ok = cx_zip_extract_stream(&r, &e, ZipWrite, ZipProgress, &x);
    cx_file_close(f);
    if (x.out && fclose(x.out)) ok = -1;
    for (i = 0; !ok && i < x.piece; i++)
    {
        PieceName(x.tmpBase, i, a, sizeof(a));
        PieceName(outPath, i, b, sizeof(b));
        if (!MoveFileA(a, b)) ok = -1;
    }
    if (ok)
    {
        for (i = 0; i < x.piece; i++)
        {
            PieceName(x.tmpBase, i, a, sizeof(a));
            PieceName(outPath, i, b, sizeof(b));
            DeleteFileA(a);
            DeleteFileA(b);
        }
        CX_WARN("[zip] %s: %s", zipFile, x.cancelled ? "cancelled" : "extraction failed");
        return -1;
    }
    CX_INFO("[zip] %s written (%d piece%s)", outPath, x.piece, x.piece > 1 ? "s" : "");
    return 0;
}

struct GameDisc
{
    char file[64];
    char inner[64];
    int zip;
};

static LARGE_INTEGER s_startT0;
static double StartMs(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)(t.QuadPart - s_startT0.QuadPart) * 1000.0 / (double)f.QuadPart;
}
static void StartMark(const char *what) { CX_INFO("[start] %s: %.0f ms", what, StartMs()); }

struct GameEntry
{
    char file[64];
    char id[8];
    char title[64];
    int format;
    u32 sizeMb;
    int zip;
    char inner[64];
    int fav;
    int disc;
    int discs;
    int plat;
    GameDisc part[CX_DISC_MAX];
};

static const char *GameName(const GameEntry *g) { return g->title[0] ? g->title : g->file; }

enum { GAME_GC = 1, GAME_WII = 2 };

static int DiscPlatform(const u8 *b, u32 n)
{
    if (n >= 0x4C && (!memcmp(b, "RVZ\x01", 4) || !memcmp(b, "WIA\x01", 4)))
    {
        u32 t = cx_load_be32(b + 0x48);
        return t == 1 ? GAME_GC : t == 2 ? GAME_WII : 0;
    }
    if (n >= 4 && !memcmp(b, "WBFS", 4)) return GAME_WII;
    if (n >= 8 && b[0] == 0xB1 && b[1] == 0x0B && b[2] == 0xC0 && b[3] == 0x01)
        return b[4] == 0 ? GAME_GC : b[4] == 1 ? GAME_WII : 0;
    if (n >= 0x20 && cx_load_be32(b + 0x18) == 0x5D1C9EA3u) return GAME_WII;
    if (n >= 0x20 && cx_load_be32(b + 0x1C) == 0xC2339F3Du) return GAME_GC;
    return 0;
}

static int GameZipped(const GameEntry *g)
{
    int k;
    if (g->zip) return 1;
    for (k = 1; k < g->discs; k++)
        if (g->part[k].zip) return 1;
    return 0;
}

static char s_discPaths[CX_DISC_MAX][160];
static int s_discCount;

static int HasExt(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && !_stricmp(name + n - e, ext);
}

static void ReadDiscHeader(const char *path, GameEntry *g)
{
    char err[96];
    CxGcHeader h;
    CxDisc *d = cx_disc_open(path, err, sizeof(err));
    g->id[0] = 0;
    g->title[0] = 0;
    if (!d)
    {
        CX_WARN("[browser] %s: %s", path, err);
        return;
    }
    if (cx_gc_read_header(d, &h) == 0)
    {
        g->plat = cx_disc_is_wii(d) ? GAME_WII : GAME_GC;
        strcpy(g->id, h.id);
        g->disc = h.discNumber;
        strncpy(g->title, h.title, sizeof(g->title) - 1);
        g->title[sizeof(g->title) - 1] = 0;
    }
    else if (cx_disc_is_wii(d))
    {
        CxWiiPart parts[8];
        CxWiiHeader wh;
        int n = cx_wii_partitions(d, parts, 8), i;
        g->plat = GAME_WII;
        for (i = 0; i < n; i++)
            if (parts[i].type == CX_WII_PART_GAME)
            {
                CxDisc *p = cx_wii_open_partition(d, &parts[i]);
                if (p && cx_wii_read_header(p, &wh) == 0)
                {
                    strcpy(g->id, wh.id);
                    strncpy(g->title, wh.title, sizeof(g->title) - 1);
                    g->title[sizeof(g->title) - 1] = 0;
                }
                cx_disc_close(p);
                break;
            }
    }
    g->format = cx_disc_format(d);
    cx_disc_close(d);
}

static void DiscCheck(const char *path, int full, char *msg, size_t msgSize)
{
    char err[96];
    CxGcHeader h;
    CxGcFst fst;
    CxDol dol;
    u8 dh[0x100];
    u8 *buf = NULL;
    LARGE_INTEGER f, t0, t1;
    double ms;
    u32 dolSize = 0;
    CxDisc *d;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    d = cx_disc_open(path, err, sizeof(err));
    if (!d)
    {
        _snprintf(msg, msgSize, "Cannot read the disc: %s", err);
        msg[msgSize - 1] = 0;
        return;
    }
    if (cx_disc_is_wii(d))
    {
        CxWiiPart parts[8];
        CxWiiHeader wh;
        CxDisc *p = NULL;
        int n = cx_wii_partitions(d, parts, 8), i;
        for (i = 0; i < n && !p; i++)
            if (parts[i].type == CX_WII_PART_GAME) p = cx_wii_open_partition(d, &parts[i]);
        if (!p || cx_wii_read_header(p, &wh) || cx_wii_fst_load(p, &wh, &fst))
            _snprintf(msg, msgSize, "Wii disc: game partition unreadable");
        else
        {
            if (cx_disc_read(p, wh.dolOffset, dh, sizeof(dh)) == 0 && cx_dol_parse(dh, 0x01800000, &dol) == 0)
            {
                dolSize = cx_dol_file_size(&dol);
                buf = (u8 *)malloc(dolSize);
                if (!buf || cx_disc_read(p, wh.dolOffset, buf, dolSize)) dolSize = 0;
            }
            QueryPerformanceCounter(&t1);
            ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
            CX_INFO("[disc] %s Wii %s: %s, fst %u entries, main.dol %u bytes, %.1f ms", wh.id,
                    cx_disc_format_name(cx_disc_format(d)), wh.title, fst.count, dolSize, ms);
            if (dolSize && full)
            {
                const u32 chunk = 1 << 20;
                u8 *cb = (u8 *)malloc(chunk);
                u32 crc = 0, k, fsize;
                u64 total = 0, off;
                const char *name;
                int isDir, bad = !cb;
                for (k = 1; k < fst.count && !bad; k++)
                {
                    u32 done = 0;
                    if (cx_wii_fst_entry(&fst, k, &name, &off, &fsize, &isDir) || isDir) continue;
                    while (done < fsize)
                    {
                        u32 nn = fsize - done < chunk ? fsize - done : chunk;
                        if (cx_disc_read(p, off + done, cb, nn))
                        {
                            CX_WARN("[disc] read failed in %s at 0x%llX", name, (unsigned long long)(off + done));
                            bad = 1;
                            break;
                        }
                        crc = (u32)crc32(crc, cb, nn);
                        done += nn;
                    }
                    total += done;
                }
                free(cb);
                QueryPerformanceCounter(&t1);
                ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
                CX_INFO("[disc] %s Wii %s: files crc32 %08X, %llu MB in %.1f s, %.1f MB/s%s", wh.id,
                        cx_disc_format_name(cx_disc_format(d)), crc, (unsigned long long)(total >> 20), ms / 1000.0,
                        total / 1048576.0 / (ms / 1000.0), bad ? " (READ ERROR)" : "");
                _snprintf(msg, msgSize, "%s (Wii): files CRC-32 %08X, %.1f MB/s%s", wh.id, crc,
                          total / 1048576.0 / (ms / 1000.0), bad ? ", read error" : "");
            }
            else if (dolSize)
                _snprintf(msg, msgSize, "%s (Wii): %u files, main.dol %u KB read in %.0f ms", wh.id, fst.count, dolSize >> 10, ms);
            else
                _snprintf(msg, msgSize, "%s (Wii): main.dol unreadable", wh.id);
            cx_gc_fst_free(&fst);
            free(buf);
        }
        msg[msgSize - 1] = 0;
        if (p) cx_disc_close(p);
        cx_disc_close(d);
        return;
    }
    if (cx_gc_read_header(d, &h) || cx_gc_fst_load(d, &h, &fst))
    {
        _snprintf(msg, msgSize, "Disc header or file table unreadable");
        msg[msgSize - 1] = 0;
        cx_disc_close(d);
        return;
    }
    if (cx_disc_read(d, h.dolOffset, dh, sizeof(dh)) == 0 && cx_dol_parse(dh, 0x01800000, &dol) == 0)
    {
        dolSize = cx_dol_file_size(&dol);
        buf = (u8 *)malloc(dolSize);
        if (!buf || cx_disc_read(d, h.dolOffset, buf, dolSize)) dolSize = 0;
    }
    QueryPerformanceCounter(&t1);
    ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    CX_INFO("[disc] %s %s: %s, fst %u entries, main.dol %u bytes entry 0x%08X, %.1f ms", h.id,
            cx_disc_format_name(cx_disc_format(d)), h.title, fst.count, dolSize, dolSize ? dol.entry : 0, ms);
    if (dolSize)
        _snprintf(msg, msgSize, "%s: %u files, main.dol %u KB read in %.0f ms", h.id, fst.count, dolSize >> 10, ms);
    else
        _snprintf(msg, msgSize, "%s: main.dol unreadable", h.id);
    msg[msgSize - 1] = 0;
    cx_gc_fst_free(&fst);
    free(buf);
    if (full)
    {
        const u32 chunk = 1 << 20;
        u64 pos = 0, size = cx_disc_size(d);
        u32 crc = 0;
        buf = (u8 *)malloc(chunk);
        QueryPerformanceCounter(&t0);
        while (buf && pos < size)
        {
            u32 n = size - pos < chunk ? (u32)(size - pos) : chunk;
            if (cx_disc_read(d, pos, buf, n)) break;
            crc = (u32)crc32(crc, buf, n);
            pos += n;
        }
        QueryPerformanceCounter(&t1);
        ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
        if (pos == size)
        {
            CX_INFO("[disc] %s crc32 %08X, %.1f s, %.1f MB/s", h.id, crc, ms / 1000.0, size / 1048576.0 / (ms / 1000.0));
            _snprintf(msg, msgSize, "%s: CRC-32 %08X, %.0f MB/s", h.id, crc, size / 1048576.0 / (ms / 1000.0));
        }
        else
        {
            CX_ERROR("[disc] %s read failed at 0x%llX", h.id, (unsigned long long)pos);
            _snprintf(msg, msgSize, "%s: read failed", h.id);
        }
        msg[msgSize - 1] = 0;
        free(buf);
    }
    cx_disc_close(d);
}

static void FavPath(char *out, size_t size)
{
    _snprintf(out, size, "%s:\\config\\favorites.txt", s_logDrive);
    out[size - 1] = 0;
}

static void FavLoad(std::vector<GameEntry> &games)
{
    char path[96], line[96];
    FILE *f;
    size_t i;
    FavPath(path, sizeof(path));
    f = fopen(path, "rb");
    if (!f) return;
    while (fgets(line, sizeof(line), f))
    {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        for (i = 0; i < games.size(); i++)
            if (!_stricmp(games[i].file, line) || (games[i].zip && !_stricmp(games[i].inner, line))) games[i].fav = 1;
    }
    fclose(f);
}

static void FavSave(const std::vector<GameEntry> &games)
{
    char path[96], dir[32];
    FILE *f;
    size_t i;
    _snprintf(dir, sizeof(dir), "%s:\\config", s_logDrive);
    dir[sizeof(dir) - 1] = 0;
    CreateDirectoryA(dir, NULL);
    FavPath(path, sizeof(path));
    f = fopen(path, "wb");
    if (!f)
    {
        CX_WARN("[browser] cannot write %s", path);
        return;
    }
    for (i = 0; i < games.size(); i++)
        if (games[i].fav) fprintf(f, "%s\r\n", games[i].zip ? games[i].inner : games[i].file);
    fclose(f);
}

static bool GameLess(const GameEntry &a, const GameEntry &b)
{
    if (a.fav != b.fav) return a.fav > b.fav;
    return _stricmp(GameName(&a), GameName(&b)) < 0;
}

static char GameLetter(const GameEntry *g)
{
    const char *p = GameName(g);
    for (; *p; p++)
    {
        char c = *p;
        if (c >= 'a' && c <= 'z') return (char)(c - 32);
        if (c >= 'A' && c <= 'Z') return c;
        if (c >= '0' && c <= '9') return '#';
    }
    return '#';
}

static int LetterJump(const std::vector<GameEntry> &g, int sel, int dir)
{
    int n = (int)g.size(), i;
#define SAME(a, b) (g[a].fav == g[b].fav && GameLetter(&g[a]) == GameLetter(&g[b]))
    if (dir > 0)
    {
        for (i = sel + 1; i < n; i++)
            if (!SAME(i, sel)) return i;
        return n - 1;
    }
    i = sel;
    while (i > 0 && SAME(i - 1, sel)) i--;
    if (i < sel) return i;
    if (i == 0) return 0;
    i--;
    while (i > 0 && SAME(i - 1, i)) i--;
#undef SAME
    return i;
}

static int LegacyInner(const char *zipPath, const char *inner, char *old, size_t size)
{
    CxZipReader r;
    CxZipEntry e;
    CxFile *f = cx_file_open(zipPath);
    int ok;
    if (!f) return 0;
    r.user = f;
    r.size = cx_file_size(f);
    r.read = ZipFileRead;
    ok = cx_zip_find_disc(&r, &e);
    cx_file_close(f);
    if (ok) return 0;
    cx_fatx_name_v1(e.name, old, size, e.size > ZIP_PIECE && !IsWbfsName(e.name) ? 2 : 0);
    return _stricmp(old, inner) != 0;
}

static void GroupDiscs(std::vector<GameEntry> &games)
{
    size_t n = games.size(), i, j;
    std::vector<int> group(n, -1);
    std::vector<std::string> stem(n);
    for (i = 0; i < n; i++)
    {
        char st[96];
        if (cx_name_disc(games[i].zip ? games[i].inner : games[i].file, st, sizeof(st)) >= 0) stem[i] = st;
        if (games[i].zip) games[i].disc = cx_name_disc(games[i].inner, NULL, 0);
    }
    for (i = 0; i < n; i++)
    {
        int members[CX_DISC_MAX * 2], count = 0, dup = 0, k, m;
        if (group[i] >= 0 || games[i].disc < 0) continue;
        for (j = i; j < n && count < CX_DISC_MAX * 2; j++)
        {
            int same;
            if (group[j] >= 0 || games[j].disc < 0) continue;
            same = j == i || (!games[i].zip && !games[j].zip && strlen(games[i].id) == 6 && !strcmp(games[i].id, games[j].id)) ||
                   (!stem[i].empty() && stem[i] == stem[j]);
            if (same) members[count++] = (int)j;
        }
        if (count < 2 || count > CX_DISC_MAX) continue;
        for (k = 0; k < count; k++)
            for (m = k + 1; m < count; m++)
                if (games[members[k]].disc == games[members[m]].disc) dup = 1;
        if (dup) continue;
        for (k = 0; k < count; k++)
            for (m = k + 1; m < count; m++)
                if (games[members[m]].disc < games[members[k]].disc)
                {
                    int t = members[k];
                    members[k] = members[m];
                    members[m] = t;
                }
        {
            GameEntry *lead = &games[members[0]];
            lead->discs = count;
            {
                char *t = strstr(lead->title, " (Disc ");
                if (!t) t = strstr(lead->title, " (Disk ");
                if (t && strchr(t, ')')) memmove(t, strchr(t, ')') + 1, strlen(strchr(t, ')') + 1) + 1);
            }
            for (k = 0; k < count; k++)
            {
                const GameEntry *g = &games[members[k]];
                strcpy(lead->part[k].file, g->file);
                strcpy(lead->part[k].inner, g->inner);
                lead->part[k].zip = g->zip;
                group[members[k]] = members[0];
                if (k) lead->sizeMb += g->sizeMb;
            }
            CX_INFO("[browser] %s: a game on %d discs", lead->zip ? lead->inner : lead->file, count);
        }
    }
    for (i = n; i-- > 0;)
        if (group[i] >= 0 && group[i] != (int)i) games.erase(games.begin() + i);
}

struct GameHdr
{
    char file[64];
    u32 sizeLo, sizeHi, timeLo, timeHi;
    char id[8];
    char title[64];
    int format, disc, plat;
    int zipBad;
    char inner[64];
    u64 zipSize;
    int legacy;
    char old[64];
};
#define GAMEHDR_MAGIC 0x43584748u
#define GAMEHDR_VERSION 1u
static const char *GameHdrPath(void) { return "game:\\cache\\gamehdr.bin"; }

static void GameHdrLoad(std::vector<GameHdr> &v)
{
    u32 head[4];
    FILE *f = fopen(GameHdrPath(), "rb");
    v.clear();
    if (!f) return;
    if (fread(head, sizeof(head), 1, f) == 1 && head[0] == GAMEHDR_MAGIC && head[1] == GAMEHDR_VERSION &&
        head[2] == (u32)sizeof(GameHdr) && head[3] < 100000)
    {
        v.resize(head[3]);
        if (head[3] && fread(&v[0], sizeof(GameHdr), head[3], f) != head[3]) v.clear();
    }
    fclose(f);
}

static void GameHdrSave(const std::vector<GameHdr> &v)
{
    u32 head[4];
    FILE *f;
    CreateDirectoryA("game:\\cache", NULL);
    f = fopen(GameHdrPath(), "wb");
    if (!f) return;
    head[0] = GAMEHDR_MAGIC;
    head[1] = GAMEHDR_VERSION;
    head[2] = (u32)sizeof(GameHdr);
    head[3] = (u32)v.size();
    fwrite(head, sizeof(head), 1, f);
    if (!v.empty()) fwrite(&v[0], sizeof(GameHdr), v.size(), f);
    fclose(f);
}

static const GameHdr *GameHdrFind(const std::vector<GameHdr> &v, const WIN32_FIND_DATAA *fd)
{
    size_t i;
    for (i = 0; i < v.size(); i++)
        if (v[i].sizeLo == fd->nFileSizeLow && v[i].sizeHi == fd->nFileSizeHigh && v[i].timeLo == fd->ftLastWriteTime.dwLowDateTime &&
            v[i].timeHi == fd->ftLastWriteTime.dwHighDateTime && !strcmp(v[i].file, fd->cFileName))
            return &v[i];
    return NULL;
}

static void GameHdrKey(GameHdr *c, const WIN32_FIND_DATAA *fd)
{
    memset(c, 0, sizeof(*c));
    strncpy(c->file, fd->cFileName, sizeof(c->file) - 1);
    c->sizeLo = fd->nFileSizeLow;
    c->sizeHi = fd->nFileSizeHigh;
    c->timeLo = fd->ftLastWriteTime.dwLowDateTime;
    c->timeHi = fd->ftLastWriteTime.dwHighDateTime;
}

static void ListGames(std::vector<GameEntry> &out)
{
    static const char *exts[] = { ".iso", ".gcm", ".ciso", ".gcz", ".rvz", ".wbfs", ".wia", ".dol", ".elf", ".zip" };
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("game:\\games\\*", &fd);
    std::vector<std::string> oldNames;
    std::vector<GameHdr> cache, seen;
    int readNow = 0, fromCache = 0;
    out.clear();
    if (h == INVALID_HANDLE_VALUE) return;
    GameHdrLoad(cache);
    do
    {
        size_t k;
        GameEntry g;
        char path[128];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        for (k = 0; k < sizeof(exts) / sizeof(exts[0]) && !HasExt(fd.cFileName, exts[k]); k++) {}
        if (k == sizeof(exts) / sizeof(exts[0])) continue;
        memset(&g, 0, sizeof(g));
        strncpy(g.file, fd.cFileName, sizeof(g.file) - 1);
        g.sizeMb = (u32)((((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow) >> 20);
        g.format = -1;
        g.disc = -1;
        if (HasExt(fd.cFileName, ".zip"))
        {
            CxZipEntry e;
            DWORD attr;
            char inPath[128], old[64];
            _snprintf(path, sizeof(path), "game:\\games\\%s", fd.cFileName);
            path[sizeof(path) - 1] = 0;
            {
                const GameHdr *c = GameHdrFind(cache, &fd);
                GameHdr n;
                if (c) { n = *c; fromCache++; }
                else
                {
                    GameHdrKey(&n, &fd);
                    n.zipBad = ZipDisc(path, &e, n.inner, sizeof(n.inner), &n.plat);
                    if (!n.zipBad)
                    {
                        n.zipSize = e.size;
                        n.legacy = LegacyInner(path, n.inner, n.old, sizeof(n.old));
                    }
                    readNow++;
                }
                seen.push_back(n);
                if (n.zipBad) continue;
                memcpy(g.inner, n.inner, sizeof(g.inner));
                g.plat = n.plat;
                e.size = n.zipSize;
                memcpy(old, n.old, sizeof(old));
                old[sizeof(old) - 1] = 0;
                if (!n.legacy) old[0] = 0;
            }
            _snprintf(inPath, sizeof(inPath), "game:\\games\\%s", g.inner);
            inPath[sizeof(inPath) - 1] = 0;
            attr = GetFileAttributesA(inPath);
            if (attr != (DWORD)-1) continue;
            g.zip = 1;
            g.sizeMb = (u32)(e.size >> 20);
            if (old[0])
            {
                strcpy(g.part[0].inner, old);
                oldNames.push_back(old);
            }
            strncpy(g.title, g.inner, sizeof(g.title) - 1);
            if (strrchr(g.title, '.')) *strrchr(g.title, '.') = 0;
            out.push_back(g);
            continue;
        }
        if (HasExt(fd.cFileName, ".dol") || HasExt(fd.cFileName, ".elf")) g.plat = GAME_GC;
        if (!HasExt(fd.cFileName, ".dol") && !HasExt(fd.cFileName, ".elf"))
        {
            _snprintf(path, sizeof(path), "game:\\games\\%s", fd.cFileName);
            path[sizeof(path) - 1] = 0;
            {
                const GameHdr *c = GameHdrFind(cache, &fd);
                GameHdr n;
                if (c)
                {
                    n = *c;
                    memcpy(g.id, n.id, sizeof(g.id));
                    memcpy(g.title, n.title, sizeof(g.title));
                    g.format = n.format;
                    g.disc = n.disc;
                    g.plat = n.plat;
                    fromCache++;
                }
                else
                {
                    ReadDiscHeader(path, &g);
                    GameHdrKey(&n, &fd);
                    memcpy(n.id, g.id, sizeof(n.id));
                    memcpy(n.title, g.title, sizeof(n.title));
                    n.format = g.format;
                    n.disc = g.disc;
                    n.plat = g.plat;
                    readNow++;
                }
                seen.push_back(n);
            }
        }
        out.push_back(g);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    {
        size_t i, j, m;
        for (i = out.size(); i-- > 0;)
        {
            GameEntry *g = &out[i];
            char inPath[128];
            if (!g->zip || !g->part[0].inner[0]) continue;
            for (j = 0, m = 0; j < oldNames.size(); j++)
                if (!_stricmp(oldNames[j].c_str(), g->part[0].inner)) m++;
            _snprintf(inPath, sizeof(inPath), "game:\\games\\%s", g->part[0].inner);
            inPath[sizeof(inPath) - 1] = 0;
            if (m == 1 && GetFileAttributesA(inPath) != (DWORD)-1)
            {
                out.erase(out.begin() + i);
                continue;
            }
            g->part[0].inner[0] = 0;
        }
    }
    if (readNow || seen.size() != cache.size()) GameHdrSave(seen);
    CX_INFO("[browser] %d files read, %d from %s", readNow, fromCache, GameHdrPath());
    StartMark("games list: files read");
    GroupDiscs(out);
    FavLoad(out);
    std::sort(out.begin(), out.end(), GameLess);
    CX_INFO("[browser] %u games in game:\\games\\", (u32)out.size());
}

static CxSystem s_sys;
static int s_softGpu;
static int s_hwGpu = 1;
static int s_frameSkip = 0;
static int s_ramXfb;
static int s_autoFix;

static u32 RamXfbHash(u32 addr, u32 w, u32 h, u32 lineBytes)
{
    u32 y, k, hash = 2166136261u;
    addr &= g_cxRamMask;
    if (!w || !h || addr + lineBytes * h > g_cxRamAlloc) return 0;
    for (y = 0; y < h; y += 8)
    {
        const u32 *p = (const u32 *)(s_sys.bus.ram + addr + y * lineBytes);
        for (k = 0; k < w / 2; k += 16) hash = (hash ^ p[k]) * 16777619u;
    }
    return hash;
}
void CachePath(char *path, size_t n, const char *name);
static void DrivePath(const char *folder, char *path, size_t n, const char *name);
static const char *CacheFile(const char *name)
{
    static char path[96];
    CachePath(path, sizeof(path), name);
    return path;
}
static int s_saveStateAt;
static int s_loadState;
static char s_stateFile[48];
static char s_saveFile[48];

static void TestStatePath(char *path, size_t n)
{
    char name[64];
    if (s_stateFile[0]) _snprintf(name, sizeof(name), "%s.cxs", s_stateFile);
    else _snprintf(name, sizeof(name), "%.6s.cxs", s_sys.gameId);
    name[sizeof(name) - 1] = 0;
    DrivePath("states", path, n, name);
}
static int s_codeCheck = -1;
static int s_gatherLimit = 4096;
static u32 s_rtRingKb = 16384, s_ptBufKb = 4096;
static int s_niFlush;
static int s_hpStores = 0;
static IDirect3DDevice9 *s_uiDev;
static char s_badge[96];

static Config s_cfg;
static char s_settingsPath[96];
static char s_profilePath[96];
static char s_osd[128];
static int s_runNote = -1;
static u32 s_gameDead;
static DWORD s_osdUntil, s_osdLife = 2000;
#define OSD_MS 2000
static int s_showFps;
static int s_debugPanel;
static u64 s_busyQpc;
static char s_fpsText[256];
static UiMenu s_menu;
static WORD s_padHeldMask[4];
static volatile int s_menuOpen;
static int s_aboutOpen;
static int s_stateSlot = 1;
static const CxPadMap *s_padMaps = s_cfg.padMap;
static const CxPadMap *s_wiiMaps = s_cfg.wiiMap;
static int s_wiiTiltIni;
static const int *s_wiiExt = s_cfg.wiiExt;
static int s_wiiWide;
static int s_rumbleOn = 1;
static u8 s_rumbleOut[4];
static u32 s_menuAt;

static void Osd(int id, int num)
{
    char en[160];
    _snprintf(s_osd, sizeof(s_osd) - 1, Tr(id), num);
    s_osd[sizeof(s_osd) - 1] = 0;
    _snprintf(en, sizeof(en) - 1, TrIn(LANG_EN, id), num);
    en[sizeof(en) - 1] = 0;
    s_osdLife = OSD_MS;
    s_osdUntil = GetTickCount() + OSD_MS;
    CX_INFO("[main] %s", en);
}

static int s_discSpeedIni = -1;
static void ApplyConfig(const Config *c)
{
    XbGxView v;
    xb_audio_set_target_ms(c->audioMs);
    g_cxDiscSpeed = s_discSpeedIni >= 0 ? s_discSpeedIni : c->discSpeed;
    v.stretch = c->stretch || (g_cxWii && s_wiiWide);
    v.zoom = c->zoom;
    v.offsetX = c->offsetX;
    v.offsetY = c->offsetY;
    v.filter = c->filter;
    v.brightness = c->brightness;
    v.vsync = c->vsync;
    v.texFilter = c->texFilter;
    g_cxGxWidescreen = c->widescreen && !g_cxWii;
    g_cxWiimoteSideways = c->wiiSideways;
    v.fxaa = c->fxaa;
    v.sharpen = c->sharpen;
    v.blur = c->blur;
    v.screen = c->screen;
    xb_gx_set_view(&v);
    s_showFps = c->showFps;
    s_debugPanel = c->debugPanel;
    s_rumbleOn = c->rumble;
    LogSetMode(c->logMode);
}
static u32 s_shots[16];
static u32 s_shotCount, s_shotNext;
static u32 s_shotEvery, s_shotAt, s_shotTo;
static u32 s_sceneAt, s_sceneFrames;

struct DbgNumbers
{
    double emu, compile, blocks, helper, events, interp;
    double presentWait, limitWait, dspWait;
    double render, pipes, vertices, backend;
    double present, swap, calls, copies;
    u32 draws, drawCalls;
    u32 textureHits, textureMisses, textureFastHits, textureRefreshes, textureUpdates, textureEvictions, textureEntries, textureUploads;
    double drawSubmit, textureBind, textureDecode;
    double parse, dsp;
    u32 shadersWaiting, drawsSkipped;
    int haveRender, haveParse, haveDsp, haveJit, haveXenos;
};
static DbgNumbers s_dbg;
enum { DBG_ROWS = 9 };
struct DbgView
{
    char title[96], footer[96];
    char value[DBG_ROWS][48], detail[DBG_ROWS][112];
    UiDebugRow rows[DBG_ROWS];
    int n;
};
static DbgView s_dbgView[2];
static volatile int s_dbgCur = -1;

static void DebugBuild(double gameFps, double speed, double vis, int cpuBusy, int ramMb)
{
    DbgView *v = &s_dbgView[(s_dbgCur < 0 ? 0 : s_dbgCur) ^ 1];
    const DbgNumbers *d = &s_dbg;
    const char *limit;
    int n = 0;
    double gpuWait = d->swap + (d->calls > 0 ? d->calls : 0);
    memset(v, 0, sizeof(*v));
    _snprintf(v->title, sizeof(v->title) - 1, "DEBUG  %d FPS  " "\xC2\xB7" "  %d%%  " "\xC2\xB7" "  %.1f VI/s", (int)(gameFps + 0.5),
              (int)(speed + 0.5), vis);
#define DBG_ROW(lbl, p) (v->rows[n].label = (lbl), v->rows[n].pct = (float)(p), v->rows[n].value = v->value[n], \
                         v->rows[n].detail = v->detail[n], n++)
    DBG_ROW("CPU Gekko (thread 0)", cpuBusy < 0 ? 0 : cpuBusy);
    if (d->haveJit)
        _snprintf(v->detail[n - 1], 111, "JIT code %.0f%%  compile %.0f%%  helpers %.0f%%  events %.0f%%  interp %.0f%%",
                  d->blocks - d->helper > 0 ? d->blocks - d->helper : 0, d->compile, d->helper, d->events, d->interp);
    DBG_ROW("CPU waits", -1);
    _snprintf(v->value[n - 1], 47, "%.0f%%", d->presentWait + d->limitWait + d->dspWait);
    _snprintf(v->detail[n - 1], 111, "for the picture %.0f%%  speed limit %.0f%%  DSP %.0f%%", d->presentWait, d->limitWait, d->dspWait);
    if (d->haveRender)
    {
        DBG_ROW("Render (thread 2)", d->render);
        if (d->pipes + d->vertices + d->backend > 0.5)
            _snprintf(v->detail[n - 1], 111, "pipes %.0f%%  vertices %.0f%%  Direct3D %.0f%%  %uK draws/s", d->pipes, d->vertices,
                      d->backend, d->draws / 1000);
        else
            _snprintf(v->detail[n - 1], 111, "%uK draws/s  (parts: drawtiming=1)", d->draws / 1000);
        DBG_ROW("GPU Xenos / V-Sync", gpuWait);
        _snprintf(v->detail[n - 1], 111, "Present wait %.0f%%  draw submit %.0f%% (%uK/s)  EFB copies %.0f%%", d->swap, d->calls,
                  d->drawCalls / 1000, d->copies);
    }
    if (d->haveParse) DBG_ROW("GPU parse (thread 5)", d->parse);
    if (d->haveDsp) DBG_ROW("DSP audio (thread 4)", d->dsp);
    if (d->haveXenos)
    {
        u32 requests = d->textureHits + d->textureMisses;
        DBG_ROW("Texture cache", requests ? (double)d->textureHits * 100.0 / (double)requests : 0.0);
        _snprintf(v->value[n - 1], 47, "%u entries", d->textureEntries);
        _snprintf(v->detail[n - 1], 111, "hit %u miss %u fast %u refresh %u update %u evict %u",
                  d->textureHits, d->textureMisses, d->textureFastHits, d->textureRefreshes, d->textureUpdates, d->textureEvictions);
    }
    DBG_ROW("Shaders", -1);
    _snprintf(v->value[n - 1], 47, "%u waiting", d->shadersWaiting);
    if (d->drawsSkipped) _snprintf(v->detail[n - 1], 111, "%u draws skipped while compiling", d->drawsSkipped);
    DBG_ROW("RAM", -1);
    _snprintf(v->value[n - 1], 47, "%d MB", ramMb);
#undef DBG_ROW
    v->n = n;
    if (speed >= 97.0) limit = "full speed";
    else if (d->haveRender && d->render >= 88.0 && d->presentWait >= 8.0)
        limit = gpuWait >= 30.0 ? "GPU (Xenos): the render thread waits for it" : "render thread (CPU work per draw)";
    else if (cpuBusy >= 88)
        limit = d->helper + d->events + d->interp >= 25.0 ? "emulated CPU: hardware/helpers in C" : "emulated CPU: generated code";
    else if (d->dspWait >= 10.0) limit = "DSP thread";
    else limit = "none clear (see the [perf] lines)";
    _snprintf(v->footer, sizeof(v->footer) - 1, "Bottleneck: %s", limit);
    s_dbgCur = (s_dbgCur < 0 ? 0 : s_dbgCur) ^ 1;
}

static void GameOverlay(void *user)
{
    s32 left = (s32)(s_osdUntil - GetTickCount());
    int fps = s_showFps && s_fpsText[0], osd = s_osd[0] && left >= 0, dbg = s_debugPanel && s_dbgCur >= 0;
    (void)user;
    if (!fps && !osd && !dbg && !s_menuOpen) return;
    UiBegin(s_uiDev);
    if (dbg && !s_menuOpen)
    {
        const DbgView *v = &s_dbgView[s_dbgCur];
        UiDebugPanel(v->title, v->rows, v->n, v->footer);
    }
    if (fps && s_showFps >= 2) UiPerfPanel(s_fpsText);
    else if (fps) UiFpsBadge(s_fpsText);
    if (s_menuOpen && s_aboutOpen) AboutDraw();
    else if (s_menuOpen) UiMenuDraw(&s_menu);
    if (osd) UiToast(s_osd, (float)((s32)s_osdLife - left), (float)s_osdLife);
    UiEnd();
}
static int s_cpuTrace;
static int s_cpuTraceCycles;
static int s_traced;
static int s_jitMap;
static int s_vmFmLevel;
static u32 s_jitProfPc;
static CxPadScript s_padScript;
static u64 s_extSwap[8][2];
static int s_extSwapN;
static int s_hasPadScript;
static u32 s_memWrite[16][2];
static int s_memWriteN;
static void ArWrite(u32 code, u32 v)
{
    u8 *q = s_sys.bus.ram + ((code & 0x01FFFFFF) & g_cxRamMask);
    switch ((code >> 25) & 3)
    {
    case 0: *q = (u8)v; break;
    case 1: cx_store_be16(q, (u16)v); break;
    default: cx_store_be32(q, v); break;
    }
}

static void PadFromXInput(int user, int front, const XINPUT_STATE *st, CxPadState *p)
{
    WORD b = st->Gamepad.wButtons;
    if (user == front && (b & XINPUT_GAMEPAD_BACK))
    {
        memset(p, 0, sizeof(*p));
        p->stickX = p->stickY = p->cX = p->cY = 128;
        if (g_cxWii)
        {
            memset(&g_cxWiiIn[user], 0, sizeof(g_cxWiiIn[user]));
            g_cxWiiIn[user].valid = 1;
            g_cxWiiIn[user].ext = s_wiiExt[user];
            g_cxWiiIn[user].nx = g_cxWiiIn[user].ny = g_cxWiiIn[user].lx = g_cxWiiIn[user].ly = 128;
            g_cxWiiIn[user].rx = g_cxWiiIn[user].ry = 128;
            g_cxWiiIn[user].ptrAbs = (u8)(s_wiiMaps[user].ptrAbs != 0);
        }
        return;
    }
    {
        CxPadInput in;
        in.buttons = b;
        in.lt = st->Gamepad.bLeftTrigger;
        in.rt = st->Gamepad.bRightTrigger;
        in.lx = st->Gamepad.sThumbLX;
        in.ly = st->Gamepad.sThumbLY;
        in.rx = st->Gamepad.sThumbRX;
        in.ry = st->Gamepad.sThumbRY;
        cx_padmap_apply(&s_padMaps[user], &in, p);
        if (g_cxWii) cx_wiimap_apply(&s_wiiMaps[user], &in, s_wiiExt[user], &g_cxWiiIn[user]);
    }
}

static_assert(CX_XB_A == XINPUT_GAMEPAD_A && CX_XB_B == XINPUT_GAMEPAD_B && CX_XB_X == XINPUT_GAMEPAD_X &&
              CX_XB_Y == XINPUT_GAMEPAD_Y && CX_XB_START == XINPUT_GAMEPAD_START && CX_XB_BACK == XINPUT_GAMEPAD_BACK &&
              CX_XB_LEFT_SHOULDER == XINPUT_GAMEPAD_LEFT_SHOULDER && CX_XB_RIGHT_SHOULDER == XINPUT_GAMEPAD_RIGHT_SHOULDER &&
              CX_XB_DPAD_UP == XINPUT_GAMEPAD_DPAD_UP && CX_XB_LEFT_THUMB == XINPUT_GAMEPAD_LEFT_THUMB,
              "cx_padmap's button bits are XInput's");

static void RumbleUpdate(int stop)
{
    int u;
    for (u = 0; u < 4; u++)
    {
        u8 want = (u8)(!stop && s_rumbleOn && s_sys.si.rumble[u]);
        if (want != s_rumbleOut[u])
        {
            XINPUT_VIBRATION v;
            v.wLeftMotorSpeed = want ? 40000 : 0;
            v.wRightMotorSpeed = want ? 40000 : 0;
            s_rumbleOut[u] = XInputSetState(u, &v) == ERROR_SUCCESS ? want : 0;
        }
    }
}

static void WriteJitMap(CxJit *j)
{
    char path[64];
    FILE *f;
    u32 i, n = 0;
    CachePath(path, sizeof(path), "harissacube_jitmap.txt");
    path[sizeof(path) - 1] = 0;
    f = fopen(path, "w");
    if (!f) return;
    for (i = 0; i < j->blockCount; i++)
        if (j->blocks[i].valid)
        {
            fprintf(f, "%08X %08X %u %llu %llu\n", j->blocks[i].pc, (u32)(uintptr_t)j->blocks[i].body,
                    j->blocks[i].insns, (unsigned long long)j->blocks[i].profTicks,
                    (unsigned long long)j->blocks[i].profEntries);
            n++;
        }
    fclose(f);
    CX_INFO("[jit] block map: %u blocks to %s (pc, host, insns, ticks, entries); C: %llu ticks", n, path,
            (unsigned long long)j->profC);
}

extern "C" DWORD XexGetModuleHandle(char *moduleName, HANDLE *module);
extern "C" DWORD XexGetProcedureAddress(HANDLE module, DWORD ordinal, void **address);
typedef BOOL (*TraceStartFn)(const char *filename);
typedef BOOL (*TraceStopFn)(void);
static TraceStartFn s_traceStart;
static TraceStopFn s_traceStop;

static int CpuTraceResolve(void)
{
    HANDLE xbdm = NULL;
    void *start = NULL, *stop = NULL;
    if (XexGetModuleHandle((char *)"xbdm.xex", &xbdm) || !xbdm)
    {
        CX_WARN("[trace] xbdm.xex is not loaded: no CPU trace");
        return 0;
    }
    if (XexGetProcedureAddress(xbdm, 133, &start) || XexGetProcedureAddress(xbdm, 136, &stop) || !start || !stop)
    {
        CX_WARN("[trace] this XBDM has no DmTraceStartRecording/DmTraceStopRecording (ordinals 133/136)");
        return 0;
    }
    s_traceStart = (TraceStartFn)start;
    s_traceStop = (TraceStopFn)stop;
    return 1;
}

static u64 MftbClock(void) { return __mftb(); }

static int IniInt(const char *path, const char *key, int def);
static void IniString(const char *path, const char *key, char *out, size_t size);

static void GpuBench(void)
{
    int n = IniInt("game:\\harissacube.ini", "gpubench", 0), k;
    HANDLE f;
    DWORD size, got;
    u8 *buf;
    u64 t0, t1, cmds = 0;
    if (n <= 0) return;
    f = CreateFileA(CacheFile("gputrace.bin"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    size = GetFileSize(f, NULL);
    buf = (u8 *)malloc(size);
    if (!buf || !ReadFile(f, buf, size, &got, NULL) || got != size || cx_system_init(&s_sys))
    {
        CloseHandle(f);
        free(buf);
        return;
    }
    CloseHandle(f);
    cx_sched_init(&s_sys.cpu.sched);
    t0 = __mftb();
    for (k = 0; k < n; k++) cmds += cx_gpu_skim(&s_sys, buf, size);
    t1 = __mftb();
    CX_INFO("[gpubench] %u bytes x %d: %llu commands, %.1f Xenon cycles per command, %.0f MB/s", (u32)size, n,
            (unsigned long long)cmds, (double)(t1 - t0) * (3.2e9 / 49.875e6) / (double)cmds,
            (double)size * n / ((double)(t1 - t0) / 49.875e6) / 1e6);
    cx_system_free(&s_sys);
    free(buf);
}

static void JitBench(void)
{
    int n = IniInt("game:\\harissacube.ini", "jitbench", 0);
    char only[32];
    if (n <= 0) return;
    IniString("game:\\harissacube.ini", "jitbenchonly", only, sizeof(only));
    if (cx_system_init(&s_sys)) return;
    if (!cx_jit_init(&s_sys, s_jitMem, JIT_BYTES, FlushIcache))
    {
        s_sys.jit->checkStores = IniInt("game:\\harissacube.ini", "codecheck", 0);
        s_sys.jit->niFlush = IniInt("game:\\harissacube.ini", "niflush", 0);
        s_sys.jit->noHpStores = !IniInt("game:\\harissacube.ini", "hpstores", 0);
        cx_jit_bench(&s_sys, MftbClock, 3.2e9 / 49.875e6, (u64)n * 1000000u, only[0] ? only : NULL);
        cx_jit_free(&s_sys);
    }
    cx_system_free(&s_sys);
}

static void LogHelperTop(u32 *h)
{
    char buf[256];
    int n, len = 0;
    for (n = 0; n < 8; n++)
    {
        u32 best = 0, k;
        for (k = 1; k < 65536; k++)
            if (h[k] > h[best]) best = k;
        if (!h[best]) break;
        len += _snprintf(buf + len, sizeof(buf) - len, " %u/%u:%u", best >> 10, best & 1023, h[best]);
        h[best] = 0;
        if (len >= (int)sizeof(buf)) break;
    }
    buf[sizeof(buf) - 1] = 0;
    CX_INFO("[perf] helper top (opcode/xo:count):%s", buf);
    memset(h, 0, 65536 * sizeof(u32));
    len = 0;
    buf[0] = 0;
    for (n = 0; n < 32; n++)
        if (g_cxExcCount[n] && len < (int)sizeof(buf) - 40)
            len += _snprintf(buf + len, sizeof(buf) - len, " %X00 x%u (last at %08X)", (u32)n, g_cxExcCount[n], g_cxExcPc[n]);
    buf[sizeof(buf) - 1] = 0;
    CX_INFO("[perf] exceptions by vector:%s", buf);
    memset(g_cxExcCount, 0, sizeof(g_cxExcCount));
}

enum { SAMPLE_SLOTS = 4096 };
struct BlockSample
{
    u32 pc, count;
};
static BlockSample s_samples[SAMPLE_SLOTS];
static volatile LONG s_samplerQuit;
static volatile u32 s_samplesTotal;

static DWORD WINAPI SamplerThread(LPVOID)
{
    u64 next = __mftb();
    while (!s_samplerQuit)
    {
        const CxJitBlock *b;
        u32 pc, h;
        while (__mftb() < next) {}
        next += 2500;
        b = s_sys.jit ? (const CxJitBlock *)s_sys.jit->cur : NULL;
        if (!b) continue;
        pc = b->pc;
        for (h = (pc >> 2) & (SAMPLE_SLOTS - 1);; h = (h + 1) & (SAMPLE_SLOTS - 1))
            if (s_samples[h].pc == pc || s_samples[h].count == 0)
            {
                s_samples[h].pc = pc;
                s_samples[h].count++;
                break;
            }
        s_samplesTotal++;
    }
    return 0;
}

static volatile u64 s_stampSamples;

static volatile int s_inSlice;
static int s_profFrom;
static DWORD WINAPI StampSampler(LPVOID)
{
    u64 next = __mftb();
    while (!s_samplerQuit)
    {
        CxJitBlock *b;
        Sleep(1);
        (void)next;
        if (!s_inSlice || s_sys.frames < (u64)s_profFrom) continue;
        b = s_sys.jit ? (CxJitBlock *)s_sys.jit->profBlock : NULL;
        if (!b) continue;
        b->profTicks++;
        s_stampSamples++;
    }
    return 0;
}

static void LogSamples(void)
{
    char buf[512];
    int n, len = 0;
    u32 total = s_samplesTotal;
    for (n = 0; n < 12 && total; n++)
    {
        u32 best = 0, k;
        for (k = 1; k < SAMPLE_SLOTS; k++)
            if (s_samples[k].count > s_samples[best].count) best = k;
        if (!s_samples[best].count) break;
        len += _snprintf(buf + len, sizeof(buf) - len, " %08X:%.1f%%", s_samples[best].pc,
                         s_samples[best].count * 100.0 / total);
        if (len >= (int)sizeof(buf)) break;
        s_samples[best].count = 0;
    }
    buf[sizeof(buf) - 1] = 0;
    CX_INFO("[perf] hot blocks (%u samples):%s", total, len ? buf : " none");
    memset(s_samples, 0, sizeof(s_samples));
    s_samplesTotal = 0;
}

static int s_heapCheck;
static volatile LONG s_heapBad;

static void HeapCheck(const char *where, int level)
{
    int r;
    if (s_heapCheck < level || s_heapBad) return;
    r = _heapchk();
    if (r != _HEAPOK && InterlockedExchange(&s_heapBad, 1) == 0)
        CX_ERROR("[heap] damaged (%d), found %s at frame %llu", r, where, (unsigned long long)s_sys.frames);
}

enum { RT_PRESENT = 1, RT_PAUSE = 2, RT_COPIES = 3, RT_PRESENT_RAM = 4 };

struct RenderThread
{
    CxGpuRing ring;
    HANDLE thread, wake, resume;
    IDirect3DDevice9 *dev;
    XbGx *gx;
    volatile LONG quit, paused, presentsDone, faults;
};

static RenderThread s_rt;
static int s_gpuThread = 1;
static int s_speedLimit = 1;
static int s_slowCpu;
static int s_slowCpuFit;
static int s_slowCpuFitNew;
static int s_slowCpuPatch;
static int s_slowCpuGame, s_slowCpuFitGame;
#define CPUCLOCK_UNSET (-99)
static int s_cpuClockIni = CPUCLOCK_UNSET;
static int s_cpuClockRow;
static u64 s_limitWait;
static u64 s_inputToPicture, s_inputToPictureN;
static int s_inFlight = 1;
static u64 s_presentWait;

enum { Q2_PIPE = 1, Q2_KEY, Q2_DRAWVS, Q2_DRAW, Q2_COPY, Q2_TMEM, Q2_PRESENT, Q2_PAUSE, Q2_WRAP, Q2_PRELOAD, Q2_DLDRAW,
       Q2_CALL, Q2_COPIES, Q2_TMEMLOAD, Q2_OWN };
enum { Q2C_DLSTORE = 1, Q2C_RESYNC };
enum { Q2W_STORE, Q2W_BIG, Q2W_TMEM, Q2W_OTHER, Q2W_COUNT };
enum { Q2_INLINE_MAX = 256 * 1024 };

struct Q2Head
{
    u32 kind, bytes;
    u32 a, b;
};

struct Q2Vs
{
    u64 dirtyMtx;
    u32 dirtyNrm, dirtyMisc;
    u32 vOff, iOff;
    const float *v;
    const u16 *idx;
};
static_assert(sizeof(Q2Vs) == 32, "Q2Vs: 32 bytes (the data after it stays 16-byte aligned)");

struct Q2
{
    u8 *buf;
    u32 size;
    volatile u32 wr, rd;
    u32 wrLocal;
    u32 rdSeen, unpublished;
    volatile LONG sleeping, quit, faults;
    HANDLE wake, thread;
    volatile LONG want, active;
    LONG owns;
    u64 switches;
    CxGxBackend proxy, *real;
    u32 pipeSerial;
    u64 keyHash;
    int keySent, pipeSent;
    Q2Head *open;
    CxGxPipe pipe;
    CxGxVsKey key;
    float consts[CX_VS_CONSTS][4];
    volatile u32 dlGen;
    u8 *tmem;
    u32 *tlutHash;
    const u8 *srcTmem;
    u32 epoch;
    struct
    {
        const float *v;
        const u16 *idx;
        u32 nv, stride, ni;
        u32 *handle;
        int result;
    } call;
    u32 spinTicks;
    volatile u64 ticksBusy;
    u64 waitTicks, waits, drains;
    u64 drainsBy[Q2W_COUNT];
};

static Q2 s_q2;
static int s_render2 = 2;
#define RTSKIP_UNSET (-99)
static int s_rtSkipIni = RTSKIP_UNSET;
static int s_rtSkip;
static int s_rtSkipAutoGame;
static int s_frameSkipIni;
static int s_rtSkipOk;
static int s_rtSkipAuto;
static int s_render2Now;
static int s_render2Thread = 4;
static u32 s_render2Spin = 200;
static u32 s_render2Kb = 4096;

static void q2_publish(void)
{
    __lwsync();
    s_q2.wr = s_q2.wrLocal;
    __sync();
    if (s_q2.sleeping) SetEvent(s_q2.wake);
}

static void q2_pause(void)
{
    int k;
    if (s_q2.sleeping) SetEvent(s_q2.wake);
    for (k = 0; k < 64; k++) YieldProcessor();
    __emit(0x7C421378);
}

static u8 *q2_reserve(u32 n)
{
    {
        u32 rd = s_q2.rdSeen, wr = s_q2.wrLocal;
        if (wr >= rd ? wr + n + 16 <= s_q2.size : wr + n + 16 < rd) return s_q2.buf + wr;
    }
    for (;;)
    {
        u32 rd = s_q2.rd, wr = s_q2.wrLocal;
        __lwsync();
        s_q2.rdSeen = rd;
        if (wr >= rd)
        {
            if (wr + n + 16 <= s_q2.size) return s_q2.buf + wr;
            if (n + 16 < rd)
            {
                Q2Head *h = (Q2Head *)(s_q2.buf + wr);
                h->kind = Q2_WRAP;
                h->bytes = 16;
                s_q2.wrLocal = 0;
                continue;
            }
        }
        else if (wr + n + 16 < rd)
            return s_q2.buf + wr;
        {
            u64 t0 = __mftb();
            q2_publish();
            q2_pause();
            s_q2.waitTicks += __mftb() - t0;
            s_q2.waits++;
        }
    }
}

static Q2Head *q2_begin(u32 kind, u32 payload)
{
    u32 n = (u32)((sizeof(Q2Head) + payload + 15) & ~15u);
    Q2Head *h = (Q2Head *)q2_reserve(n);
    {
        u8 *a = (u8 *)(((uintptr_t)h + 127) & ~(uintptr_t)127), *e = (u8 *)h + n;
        for (; a + 128 <= e; a += 128) __dcbz128(0, a);
    }
    h->kind = kind;
    h->bytes = n;
    return h;
}

static void q2_end(Q2Head *h)
{
    s_q2.wrLocal += h->bytes;
    if (++s_q2.unpublished >= 32)
    {
        s_q2.unpublished = 0;
        q2_publish();
    }
}

static void q2_flush(Q2Head *h)
{
    s_q2.wrLocal += h->bytes;
    s_q2.unpublished = 0;
    q2_publish();
}

static void q2_drain(int why)
{
    u64 t0 = __mftb();
    s_q2.drainsBy[why]++;
    q2_publish();
    while (s_q2.rd != s_q2.wr && !s_q2.quit) q2_pause();
    __lwsync();
    s_q2.waitTicks += __mftb() - t0;
    s_q2.drains++;
}

static CxGxPipe s_q2Sent;
static void q2_pipe(const CxGxPipe *p)
{
    Q2Head *h;
    if (s_q2.epoch != g_cxGxEpoch)
    {
        s_q2.epoch = g_cxGxEpoch;
        s_q2.pipeSent = s_q2.keySent = 0;
        h = q2_begin(Q2_CALL, 0);
        h->a = Q2C_RESYNC;
        q2_flush(h);
        q2_drain(Q2W_OTHER);
    }
    if (s_q2.pipeSent && p->serial == s_q2.pipeSerial) return;
    s_q2.pipeSerial = p->serial;
    s_q2Sent.serial = p->serial;
    if (s_q2.pipeSent && !memcmp(&s_q2Sent, p, sizeof(*p))) return;
    s_q2.pipeSent = 1;
    memcpy(&s_q2Sent, p, sizeof(*p));
    h = q2_begin(Q2_PIPE, sizeof(*p));
    memcpy(h + 1, p, sizeof(*p));
    q2_end(h);
}

static void q2_key(const CxGxVsKey *k)
{
    Q2Head *h;
    if (s_q2.keySent && k->hash == s_q2.keyHash) return;
    h = q2_begin(Q2_KEY, sizeof(*k));
    memcpy(h + 1, k, sizeof(*k));
    q2_end(h);
    s_q2.keyHash = k->hash;
    s_q2.keySent = 1;
}

static u32 q2_rows(u64 mtx, u32 nrm, u32 misc, u8 *rows)
{
    u32 n = 0, i, k;
    while (mtx)
    {
        i = 63 - (u32)_CountLeadingZeros64(mtx & (0 - mtx));
        rows[n++] = (u8)i;
        mtx &= mtx - 1;
    }
    while (nrm)
    {
        i = 31 - (u32)_CountLeadingZeros(nrm & (0 - nrm));
        rows[n++] = (u8)(64 + i);
        nrm &= nrm - 1;
    }
    if (!misc) return n;
    for (i = 0; i < 8; i++)
        if ((misc >> i) & 1)
            for (k = 0; k < 5; k++) rows[n++] = (u8)(96 + 5 * i + k);
    if ((misc >> 8) & 1)
        for (k = 136; k < 172; k++) rows[n++] = (u8)k;
    if ((misc >> 9) & 1)
        for (k = CX_VS_DECODE; k < CX_VS_CONSTS; k++) rows[n++] = (u8)k;
    return n;
}

static Q2Head *q2_vs_head(u32 kind, const CxGxVsDraw *d, u32 extra, Q2Vs **vs, u8 **q)
{
    u8 rows[256];
    u32 nRows = q2_rows(d->dirtyMtx, d->dirtyNrm, d->dirtyMisc, rows), i;
    Q2Head *h = q2_begin(kind, (u32)sizeof(Q2Vs) + nRows * 16 + extra);
    Q2Vs *r = (Q2Vs *)(h + 1);
    u32 *c = (u32 *)(r + 1);
    r->dirtyMtx = d->dirtyMtx;
    r->dirtyNrm = d->dirtyNrm;
    r->dirtyMisc = d->dirtyMisc;
    r->vOff = r->iOff = 0;
    r->v = NULL;
    r->idx = NULL;
    for (i = 0; i < nRows; i++, c += 4)
    {
        const u32 *s = (const u32 *)d->consts[rows[i]];
        c[0] = s[0], c[1] = s[1], c[2] = s[2], c[3] = s[3];
    }
    *vs = r;
    *q = (u8 *)c;
    return h;
}

static void Q2DrawVs(void *user, const CxGxPipe *p, const CxGxVsDraw *d)
{
    u32 stride = cx_gx_vs_stride(d->key->inputs), vb = (d->count * stride + 15) & ~15u, ib = d->indexCount * 2;
    Q2Head *h;
    Q2Vs *r;
    u8 *q;
    (void)user;
    q2_pipe(p);
    q2_key(d->key);
    if (vb + ib <= Q2_INLINE_MAX)
    {
        h = q2_vs_head(Q2_DRAWVS, d, vb + ib, &r, &q);
        r->vOff = (u32)(q - (u8 *)h);
        r->iOff = r->vOff + vb;
        memcpy(q, d->vertices, d->count * stride);
        memcpy(q + vb, d->indices, ib);
        h->a = d->count;
        h->b = d->indexCount;
        q2_end(h);
        return;
    }
    h = q2_vs_head(Q2_DRAWVS, d, 0, &r, &q);
    r->v = d->vertices;
    r->idx = d->indices;
    h->a = d->count;
    h->b = d->indexCount;
    q2_flush(h);
    q2_drain(Q2W_BIG);
}

static float *Q2VsBegin(void *user, const CxGxPipe *p, const CxGxVsDraw *d, u16 **idx, u32 *base)
{
    u32 stride = cx_gx_vs_stride(d->key->inputs), vb = (d->count * stride + 15) & ~15u, ib = d->indexCount * 2;
    Q2Head *h;
    Q2Vs *r;
    u8 *q;
    (void)user;
    if ((d->key->inputs & CX_VS_MERGE) || vb + ib > Q2_INLINE_MAX) return NULL;
    q2_pipe(p);
    q2_key(d->key);
    h = q2_vs_head(Q2_DRAWVS, d, vb + ib, &r, &q);
    r->vOff = (u32)(q - (u8 *)h);
    r->iOff = r->vOff + vb;
    s_q2.open = h;
    *idx = (u16 *)((u8 *)h + r->iOff);
    *base = 0;
    return (float *)q;
}

static void Q2VsEnd(void *user, u32 count, u32 indexCount)
{
    Q2Head *h = s_q2.open;
    (void)user;
    if (!h) return;
    s_q2.open = NULL;
    h->a = count;
    h->b = indexCount;
    h->bytes = (((Q2Vs *)(h + 1))->iOff + indexCount * 2 + 15) & ~15u;
    q2_end(h);
}

static void Q2DlDraw(void *user, const CxGxPipe *p, const CxGxVsDraw *d, const CxGxDlCached *c)
{
    Q2Head *h;
    Q2Vs *r;
    u8 *q;
    (void)user;
    q2_pipe(p);
    q2_key(d->key);
    h = q2_vs_head(Q2_DLDRAW, d, sizeof(*c), &r, &q);
    memcpy(q, c, sizeof(*c));
    q2_end(h);
}

static int Q2DlStore(void *user, const float *v, u32 nv, u32 stride, const u16 *idx, u32 ni, u32 handle[4])
{
    Q2Head *h;
    (void)user;
    s_q2.call.v = v;
    s_q2.call.nv = nv;
    s_q2.call.stride = stride;
    s_q2.call.idx = idx;
    s_q2.call.ni = ni;
    s_q2.call.handle = handle;
    s_q2.call.result = 0;
    h = q2_begin(Q2_CALL, 0);
    h->a = Q2C_DLSTORE;
    q2_flush(h);
    q2_drain(Q2W_STORE);
    return s_q2.call.result;
}

static u32 Q2DlGen(void *user)
{
    (void)user;
    return s_q2.dlGen;
}

static int Q2DlPaused(void *user)
{
    (void)user;
    return s_q2.real->dlPaused(s_q2.real->user);
}

static void Q2Draw(void *user, const CxGxPipe *p, const CxGxVertex *v, u32 count)
{
    Q2Head *h;
    (void)user;
    q2_pipe(p);
    if (count * sizeof(*v) <= Q2_INLINE_MAX)
    {
        h = q2_begin(Q2_DRAW, count * sizeof(*v));
        h->a = count;
        h->b = 0;
        memcpy(h + 1, v, count * sizeof(*v));
        q2_end(h);
        return;
    }
    h = q2_begin(Q2_DRAW, sizeof(v));
    h->a = count;
    h->b = 1;
    memcpy(h + 1, &v, sizeof(v));
    q2_flush(h);
    q2_drain(Q2W_BIG);
}

static void Q2Copy(void *user, const CxGxCopy *c)
{
    Q2Head *h;
    (void)user;
    h = q2_begin(Q2_COPY, sizeof(*c));
    memcpy(h + 1, c, sizeof(*c));
    q2_end(h);
}

static void Q2Preload(void *user, u32 ramAddr, u32 tmemLine)
{
    Q2Head *h;
    (void)user;
    h = q2_begin(Q2_PRELOAD, 0);
    h->a = ramAddr;
    h->b = tmemLine;
    q2_end(h);
}

static void Q2TmemLoaded(void *user, u32 dst, u32 n, const u8 *bytes, u32 hash)
{
    Q2Head *h;
    (void)user;
    if (dst >= CX_TMEM_SIZE || n > CX_TMEM_SIZE - dst) return;
    if (n > Q2_INLINE_MAX)
    {
        h = q2_begin(Q2_CALL, 0);
        h->a = Q2C_RESYNC;
        q2_flush(h);
        q2_drain(Q2W_TMEM);
        return;
    }
    h = q2_begin(Q2_TMEMLOAD, 16 + n);
    h->a = dst;
    h->b = n;
    *(u32 *)(h + 1) = hash;
    memcpy((u8 *)(h + 1) + 16, bytes, n);
    q2_end(h);
}

static void q2_replay(Q2Head *h)
{
    CxGxBackend *be = s_q2.real;
    switch (h->kind)
    {
    case Q2_PIPE:
    {
        u32 m;
        memcpy(&s_q2.pipe, h + 1, sizeof(s_q2.pipe));
        for (m = 0; m < 8; m++)
        {
            const u8 *t = s_q2.pipe.tex[m].tlut;
            if (t && (u32)(t - s_q2.srcTmem) < CX_TMEM_SIZE) s_q2.pipe.tex[m].tlut = s_q2.tmem + (t - s_q2.srcTmem);
        }
        break;
    }
    case Q2_TMEMLOAD:
    {
        u32 i, hash = *(const u32 *)(h + 1);
        if (be->tmemWrite) be->tmemWrite(be->user);
        memcpy(s_q2.tmem + h->a, (const u8 *)(h + 1) + 16, h->b);
        for (i = h->a >> 9; i < (h->a + h->b + 511) >> 9 && i < (CX_TMEM_SIZE >> 9); i++) s_q2.tlutHash[i] = hash;
        break;
    }
    case Q2_KEY: memcpy(&s_q2.key, h + 1, sizeof(s_q2.key)); break;
    case Q2_DRAWVS:
    case Q2_DLDRAW:
    {
        CxGxVsDraw d;
        u8 rows[256];
        const Q2Vs *r = (const Q2Vs *)(h + 1);
        const u32 *c = (const u32 *)(r + 1);
        u32 nRows = q2_rows(r->dirtyMtx, r->dirtyNrm, r->dirtyMisc, rows), i;
        for (i = 0; i < nRows; i++, c += 4)
        {
            u32 *t = (u32 *)s_q2.consts[rows[i]];
            t[0] = c[0], t[1] = c[1], t[2] = c[2], t[3] = c[3];
        }
        d.key = &s_q2.key;
        d.consts = (const float (*)[4])s_q2.consts;
        d.dirtyMtx = r->dirtyMtx;
        d.dirtyNrm = r->dirtyNrm;
        d.dirtyMisc = r->dirtyMisc;
        d.slot = 0;
        if (h->kind == Q2_DLDRAW)
        {
            const CxGxDlCached *dl = (const CxGxDlCached *)c;
            d.vertices = NULL;
            d.indices = NULL;
            d.count = dl->nv;
            d.indexCount = dl->ni;
            be->dlDraw(be->user, &s_q2.pipe, &d, dl);
            break;
        }
        d.count = h->a;
        d.indexCount = h->b;
        d.vertices = r->vOff ? (const float *)((const u8 *)h + r->vOff) : r->v;
        d.indices = r->vOff ? (const u16 *)((const u8 *)h + r->iOff) : r->idx;
        be->drawVs(be->user, &s_q2.pipe, &d);
        break;
    }
    case Q2_DRAW:
        if (h->b)
        {
            const CxGxVertex *v;
            memcpy(&v, h + 1, sizeof(v));
            be->draw(be->user, &s_q2.pipe, v, h->a);
        }
        else be->draw(be->user, &s_q2.pipe, (const CxGxVertex *)(h + 1), h->a);
        break;
    case Q2_COPY: be->copy(be->user, (const CxGxCopy *)(h + 1)); break;
    case Q2_TMEM: if (be->tmemWrite) be->tmemWrite(be->user); break;
    case Q2_PRELOAD: if (be->preload) be->preload(be->user, h->a, h->b); break;
    case Q2_CALL:
        if (h->a == Q2C_DLSTORE)
        {
            s_q2.call.result = be->dlStore(be->user, s_q2.call.v, s_q2.call.nv, s_q2.call.stride, s_q2.call.idx,
                                           s_q2.call.ni, s_q2.call.handle);
            s_q2.dlGen = be->dlGen(be->user);
        }
        else if (h->a == Q2C_RESYNC)
        {
            if (be->tmemWrite) be->tmemWrite(be->user);
            s_q2.srcTmem = s_rt.ring.rs->gx->tmem;
            memcpy(s_q2.tmem, s_q2.srcTmem, CX_TMEM_SIZE);
            memcpy(s_q2.tlutHash, cx_gx_tlut_hashes(), (CX_TMEM_SIZE >> 9) * sizeof(u32));
        }
        break;
    case Q2_COPIES: xb_gx_copies_to_ram(s_rt.gx); break;
    case Q2_OWN:
        if (h->a && !s_q2.owns) s_rt.dev->AcquireThreadOwnership();
        else if (!h->a && s_q2.owns) s_rt.dev->ReleaseThreadOwnership();
        s_q2.owns = h->a != 0;
        break;
    case Q2_PRESENT:
        if (h->b == RT_PRESENT_RAM) xb_gx_present_ram(s_rt.gx, h->a, GameOverlay, NULL);
        else xb_gx_present(s_rt.gx, h->a, GameOverlay, NULL);
        InterlockedIncrement(&s_rt.presentsDone);
        break;
    case Q2_PAUSE:
        s_rt.dev->ReleaseThreadOwnership();
        InterlockedExchange(&s_rt.paused, 1);
        WaitForSingleObject(s_rt.resume, INFINITE);
        s_rt.dev->AcquireThreadOwnership();
        InterlockedExchange(&s_rt.paused, 0);
        break;
    }
}

static int q2_consume(void)
{
    u32 rd = s_q2.rd, wr = s_q2.wr, k = 0;
    u64 t0;
    if (rd == wr) return 0;
    __lwsync();
    t0 = __mftb();
    __try
    {
        while (rd != wr)
        {
            Q2Head *h = (Q2Head *)(s_q2.buf + rd);
            if (h->kind == Q2_WRAP)
            {
                rd = 0;
                continue;
            }
            q2_replay(h);
            rd += h->bytes;
            if (!(++k & 63) && rd != wr)
            {
                __lwsync();
                s_q2.rd = rd;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (InterlockedIncrement(&s_q2.faults) < 4) CX_ERROR("[render2] exception replaying the draws");
        rd = wr;
    }
    __lwsync();
    s_q2.rd = rd;
    s_q2.ticksBusy += __mftb() - t0;
    return 1;
}

static DWORD WINAPI Rt2Main(LPVOID)
{
    while (!s_q2.quit)
    {
        u64 until;
        if (q2_consume()) continue;
        until = __mftb() + s_q2.spinTicks;
        while (s_q2.wr == s_q2.rd && !s_q2.quit && __mftb() < until) YieldProcessor();
        __emit(0x7C421378);
        if (s_q2.wr != s_q2.rd) continue;
        s_q2.sleeping = 1;
        __sync();
        if (s_q2.wr == s_q2.rd && !s_q2.quit) WaitForSingleObject(s_q2.wake, s_q2.active ? 4 : 100);
        s_q2.sleeping = 0;
    }
    if (s_q2.owns) s_rt.dev->ReleaseThreadOwnership();
    return 0;
}

static int Rt2Start(void)
{
    CxSystem *rs = s_rt.ring.rs;
    memset(&s_q2, 0, sizeof(s_q2));
    s_q2.size = (s_render2Kb < 1024 ? 1024 : s_render2Kb > 32768 ? 32768 : s_render2Kb) << 10;
    s_q2.buf = (u8 *)cx_big_alloc(s_q2.size);
    s_q2.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    s_q2.tmem = (u8 *)cx_big_alloc(CX_TMEM_SIZE + (CX_TMEM_SIZE >> 9) * sizeof(u32));
    if (!s_q2.buf || !s_q2.wake || !s_q2.tmem || !rs->gxBackend) goto fail;
    s_q2.tlutHash = (u32 *)(s_q2.tmem + CX_TMEM_SIZE);
    s_q2.want = s_render2 == 1;
    s_q2.real = rs->gxBackend;
    s_q2.spinTicks = s_render2Spin * 50;
    s_q2.dlGen = s_q2.real->dlGen ? s_q2.real->dlGen(s_q2.real->user) : 0;
    s_q2.proxy = *s_q2.real;
    s_q2.proxy.user = &s_q2;
    s_q2.proxy.draw = Q2Draw;
    s_q2.proxy.copy = Q2Copy;
    s_q2.proxy.drawVs = s_q2.real->drawVs ? Q2DrawVs : NULL;
    s_q2.proxy.tmemWrite = NULL;
    s_q2.proxy.tmemLoaded = Q2TmemLoaded;
    s_q2.proxy.preload = s_q2.real->preload ? Q2Preload : NULL;
    s_q2.proxy.vsBegin = s_q2.real->drawVs && s_q2.real->vsBegin ? Q2VsBegin : NULL;
    s_q2.proxy.vsEnd = s_q2.real->drawVs && s_q2.real->vsBegin ? Q2VsEnd : NULL;
    s_q2.proxy.vsFetchBegin = NULL;
    {
        int dl = s_q2.real->dlStore && s_q2.real->dlDraw && s_q2.real->dlGen;
        s_q2.proxy.dlStore = dl ? Q2DlStore : NULL;
        s_q2.proxy.dlDraw = dl ? Q2DlDraw : NULL;
        s_q2.proxy.dlGen = dl ? Q2DlGen : NULL;
        s_q2.proxy.dlPaused = dl && s_q2.real->dlPaused ? Q2DlPaused : NULL;
    }
    g_cxGxMerge = 0;
    s_q2.thread = CreateThread(NULL, 256 * 1024, Rt2Main, NULL, CREATE_SUSPENDED, NULL);
    if (!s_q2.thread) goto fail;
    XSetThreadProcessor(s_q2.thread, s_render2Thread);
    ResumeThread(s_q2.thread);
    CX_INFO("[render] second render thread (Direct3D) on hardware thread %d, %s", s_render2Thread,
            s_render2 == 1 ? "always" : "while the CPU waits for the render thread");
    return 0;
fail:
    if (s_q2.wake) CloseHandle(s_q2.wake);
    cx_big_free(s_q2.buf);
    cx_big_free(s_q2.tmem);
    memset(&s_q2, 0, sizeof(s_q2));
    return -1;
}

static void q2_switch(int on)
{
    CxSystem *rs = s_rt.ring.rs;
    Q2Head *h;
    if (!s_q2.thread || (on != 0) == (s_q2.active != 0)) return;
    if (on)
    {
        memcpy(s_q2.consts, rs->gx->vsConst, sizeof(s_q2.consts));
        s_q2.srcTmem = rs->gx->tmem;
        memcpy(s_q2.tmem, s_q2.srcTmem, CX_TMEM_SIZE);
        memcpy(s_q2.tlutHash, cx_gx_tlut_hashes(), (CX_TMEM_SIZE >> 9) * sizeof(u32));
        cx_gx_tlut_replica(s_q2.tmem, s_q2.tlutHash);
        s_q2.epoch = g_cxGxEpoch;
        s_q2.pipeSent = s_q2.keySent = 0;
        s_q2.open = NULL;
        s_q2.dlGen = s_q2.real->dlGen ? s_q2.real->dlGen(s_q2.real->user) : 0;
        s_rt.dev->ReleaseThreadOwnership();
        h = q2_begin(Q2_OWN, 0);
        h->a = 1;
        q2_flush(h);
        rs->gxBackend = &s_q2.proxy;
        s_q2.active = 1;
    }
    else
    {
        h = q2_begin(Q2_OWN, 0);
        h->a = 0;
        q2_flush(h);
        q2_drain(Q2W_OTHER);
        s_rt.dev->AcquireThreadOwnership();
        rs->gxBackend = s_q2.real;
        s_q2.active = 0;
    }
    s_q2.switches++;
}

static void Rt2Stop(void)
{
    if (!s_q2.thread) return;
    q2_drain(Q2W_OTHER);
    s_q2.quit = 1;
    SetEvent(s_q2.wake);
    WaitForSingleObject(s_q2.thread, INFINITE);
    CloseHandle(s_q2.thread);
    CloseHandle(s_q2.wake);
    s_rt.ring.rs->gxBackend = s_q2.real;
    cx_gx_tlut_replica(NULL, NULL);
    cx_big_free(s_q2.buf);
    cx_big_free(s_q2.tmem);
    memset(&s_q2, 0, sizeof(s_q2));
}

static void RtKick(void *user) { SetEvent(((RenderThread *)user)->wake); }

static void RtYield(void *) { Sleep(0); }

static void RtSpecial(void *user, u32 kind, u32 arg)
{
    RenderThread *t = (RenderThread *)user;
    if (kind == RT_COPIES)
    {
        if (s_q2.active)
        {
            q2_flush(q2_begin(Q2_COPIES, 0));
            q2_drain(Q2W_OTHER);
        }
        else xb_gx_copies_to_ram(t->gx);
        return;
    }
    if (kind == RT_PRESENT || kind == RT_PRESENT_RAM) cx_gx_rt_present();
    if ((kind == RT_PRESENT || kind == RT_PRESENT_RAM) && g_cxThpPending)
    {
        cx_thp_flush();
    }
    if (s_q2.active)
    {
        Q2Head *h = q2_begin(kind == RT_PRESENT || kind == RT_PRESENT_RAM ? Q2_PRESENT : Q2_PAUSE, 0);
        h->a = arg;
        h->b = kind;
        q2_flush(h);
        if (kind != RT_PAUSE && !s_q2.want) q2_switch(0);
        return;
    }
    if (kind == RT_PRESENT || kind == RT_PRESENT_RAM)
    {
        HeapCheck("render thread, before a present", 2);
        if (kind == RT_PRESENT_RAM) xb_gx_present_ram(t->gx, arg, GameOverlay, NULL);
        else xb_gx_present(t->gx, arg, GameOverlay, NULL);
        InterlockedIncrement(&t->presentsDone);
        if (s_q2.thread && s_q2.want) q2_switch(1);
    }
    else if (kind == RT_PAUSE)
    {
        t->dev->ReleaseThreadOwnership();
        InterlockedExchange(&t->paused, 1);
        WaitForSingleObject(t->resume, INFINITE);
        t->dev->AcquireThreadOwnership();
        InterlockedExchange(&t->paused, 0);
    }
}

static int RtConsume(CxGpuRing *r)
{
    __try
    {
        return cx_gpu_ring_consume(r) != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (InterlockedIncrement(&s_rt.faults) < 4) CX_ERROR("[render] exception in the render thread");
        r->rd = r->wr;
        return 0;
    }
}

static DWORD WINAPI RtMain(LPVOID p)
{
    RenderThread *t = (RenderThread *)p;
    CxGpuRing *r = &t->ring;
    t->dev->AcquireThreadOwnership();
    if (s_q2.thread && s_q2.want) q2_switch(1);
    while (!t->quit)
    {
        int spin;
        if (RtConsume(r)) continue;
        if (s_q2.active && s_q2.unpublished)
        {
            s_q2.unpublished = 0;
            q2_publish();
        }
        for (spin = 0; spin < 4000 && r->wr == r->rd && !t->quit; spin++) {}
        if (r->wr != r->rd) continue;
        r->sleeping = 1;
        __sync();
        if (r->wr == r->rd && !t->quit) WaitForSingleObject(t->wake, 4);
        r->sleeping = 0;
    }
    q2_switch(0);
    t->dev->ReleaseThreadOwnership();
    return 0;
}

static int s_cpuThread = 0;
static int s_rtThread = 2;
static int RtStart(IDirect3DDevice9 *dev, XbGx *gx)
{
    memset(&s_rt, 0, sizeof(s_rt));
    s_rt.dev = dev;
    s_rt.gx = gx;
    s_rt.ring.kick = RtKick;
    s_rt.ring.yield = RtYield;
    s_rt.ring.special = RtSpecial;
    s_rt.ring.user = &s_rt;
    s_rt.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    s_rt.resume = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!s_rt.wake || !s_rt.resume || cx_gpu_split_begin(&s_sys, &s_rt.ring, s_rtRingKb << 10)) goto fail;
    {
        CxSplitConfig sc;
        int taken = (IniInt("game:\\harissacube.ini", "split", 1) && !g_cxWii && cx_split_config_for(s_sys.gameId, &sc)) ||
                    IniInt("game:\\harissacube.ini", "core2", 0);
        s_render2Now = s_render2 && !taken;
        if (s_render2 && taken) CX_INFO("[render] render2: off for this game (a second emulated CPU)");
    }
    if (s_render2Now && Rt2Start()) CX_WARN("[render] no second render thread");
    dev->ReleaseThreadOwnership();
    s_rt.thread = CreateThread(NULL, 1024 * 1024, RtMain, &s_rt, CREATE_SUSPENDED, NULL);
    if (!s_rt.thread)
    {
        dev->AcquireThreadOwnership();
        cx_gpu_split_end(&s_sys);
        goto fail;
    }
    XSetThreadProcessor(s_rt.thread, s_rtThread);
    ResumeThread(s_rt.thread);
    CX_INFO("[render] render thread on hardware thread %d", s_rtThread);
    return 0;
fail:
    if (s_rt.wake) CloseHandle(s_rt.wake);
    if (s_rt.resume) CloseHandle(s_rt.resume);
    s_rt.wake = s_rt.resume = NULL;
    CX_WARN("[render] no render thread: the CPU thread draws");
    return -1;
}

static int s_parseThread = -1;
static int s_parseHw = 5;
static u32 s_gpuLatency = 200000;
static CRITICAL_SECTION s_vtxLock;
static int s_vtxLockInit;
static void VtxLockEnter(void) { EnterCriticalSection(&s_vtxLock); }
static void VtxLockLeave(void) { LeaveCriticalSection(&s_vtxLock); }
static int s_vtxParse;
static int s_xfSnap;
#define NormalPriority() __emit(0x7C421378)
static u32 s_spinTicks = 10000;
static u32 s_gpuWindow = 131072;
static struct ParseThread
{
    CxGpuParser p;
    HANDLE thread, wake;
    volatile LONG quit, faults;
} s_pt;

static u64 s_kickTicks[2];

static void PtKick(void *user)
{
    u64 t0 = __mftb();
    SetEvent(((ParseThread *)user)->wake);
    s_kickTicks[0] += __mftb() - t0;
}

static void PtYield(void *) { Sleep(0); }

static int PtRun(CxGpuParser *p)
{
    __try
    {
        return cx_gpu_parser_run(p) != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (InterlockedIncrement(&s_pt.faults) < 4) CX_ERROR("[parse] exception in the parse thread");
        p->done = p->seq;
        p->rd = p->wr;
        return 0;
    }
}

static DWORD WINAPI PtMain(LPVOID arg)
{
    ParseThread *t = (ParseThread *)arg;
    CxGpuParser *p = &t->p;
    while (!t->quit)
    {
        u64 until;
        if (PtRun(p)) continue;
        until = __mftb() + s_spinTicks;
        while (p->wr == p->rd && !t->quit && __mftb() < until) YieldProcessor();
        NormalPriority();
        if (p->wr != p->rd) continue;
        p->sleeping = 1;
        __sync();
        if (p->wr == p->rd && !t->quit) WaitForSingleObject(t->wake, 4);
        p->sleeping = 0;
    }
    return 0;
}

static void PtStart(void)
{
    memset(&s_pt, 0, sizeof(s_pt));
    if (!s_parseThread) return;
    s_parseHw = s_parseThread > 0 ? s_parseThread : s_vtxParse < 0 && cx_game_profile(s_sys.gameId)->vtxParse ? 1 : 5;
    s_pt.p.kick = PtKick;
    s_pt.p.yield = PtYield;
    s_pt.p.user = &s_pt;
    s_pt.p.window = s_gpuWindow;
    s_pt.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    {
        int snap = cx_game_profile(s_sys.gameId)->gpuSnap;
        s_rt.ring.convert = s_vtxParse >= 0 ? s_vtxParse : snap || cx_game_profile(s_sys.gameId)->vtxParse;
        if (!s_vtxLockInit)
        {
            InitializeCriticalSection(&s_vtxLock);
            s_vtxLockInit = 1;
        }
        g_cxGxVtxLock = s_rt.ring.convert ? VtxLockEnter : NULL;
        g_cxGxVtxUnlock = s_rt.ring.convert ? VtxLockLeave : NULL;
        g_cxGxVtxNoReset = s_rt.ring.convert != 0;
        g_cxXfSnap = s_xfSnap >= 0 ? s_xfSnap : snap;
        if (s_rt.ring.convert || g_cxXfSnap)
            CX_INFO("[gpu] parse thread: vertices converted %d, indexed XF loads read %d", s_rt.ring.convert, g_cxXfSnap);
    }
    if (!s_pt.wake || cx_gpu_parser_begin(&s_sys, &s_pt.p, s_ptBufKb << 10, s_gpuLatency)) goto fail;
    s_pt.thread = CreateThread(NULL, 256 * 1024, PtMain, &s_pt, CREATE_SUSPENDED, NULL);
    if (!s_pt.thread)
    {
        cx_gpu_parser_end(&s_sys);
        goto fail;
    }
    XSetThreadProcessor(s_pt.thread, s_parseHw);
    ResumeThread(s_pt.thread);
    CX_INFO("[parse] parse thread on hardware thread %d, PE events %u cycles after their bytes, on multiples of %u",
            s_parseHw, s_gpuLatency, s_pt.p.window);
    return;
fail:
    if (s_pt.wake) CloseHandle(s_pt.wake);
    s_pt.wake = NULL;
    CX_WARN("[parse] no parse thread: the CPU thread parses");
}

static void PtStop(void)
{
    if (!s_pt.thread) return;
    cx_gpu_ring_sync(&s_sys);
    s_pt.quit = 1;
    SetEvent(s_pt.wake);
    WaitForSingleObject(s_pt.thread, INFINITE);
    cx_gpu_parser_end(&s_sys);
    CloseHandle(s_pt.thread);
    CloseHandle(s_pt.wake);
    s_pt.thread = s_pt.wake = NULL;
}

static int s_dspThread = 4;
static u32 s_dspLatency = 40000;
static u32 s_dspWindow = 16384;
static struct DspThread
{
    CxDspWorker w;
    HANDLE thread, wake;
    volatile LONG quit, faults;
} s_dt;

static void DtKick(void *user)
{
    u64 t0 = __mftb();
    SetEvent(((DspThread *)user)->wake);
    s_kickTicks[1] += __mftb() - t0;
}

static int DtRun(CxDspWorker *w)
{
    __try
    {
        return cx_dsp_worker_run(w) != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (InterlockedIncrement(&s_dt.faults) < 4) CX_ERROR("[dsp] exception in the DSP thread");
        w->capturing = 0;
        w->outEnd[w->done % CX_DSPW_QUEUE] = w->outWr;
        w->done = w->done + 1;
        return 1;
    }
}

static DWORD WINAPI DtMain(LPVOID arg)
{
    DspThread *t = (DspThread *)arg;
    CxDspWorker *w = &t->w;
    while (!t->quit)
    {
        u64 until;
        if (DtRun(w)) continue;
        until = __mftb() + s_spinTicks;
        while (w->inWr == w->done && !t->quit && __mftb() < until) YieldProcessor();
        NormalPriority();
        if (w->inWr != w->done) continue;
        w->sleeping = 1;
        __sync();
        if (w->inWr == w->done && !t->quit) WaitForSingleObject(t->wake, 4);
        w->sleeping = 0;
    }
    return 0;
}

static int s_dspYieldSmt = 1;
static void DtYieldSmt(void *)
{
    int k;
    for (k = 0; k < 32; k++) YieldProcessor();
    NormalPriority();
}

static int s_dtHw;
static void DtStart(void)
{
    memset(&s_dt, 0, sizeof(s_dt));
    s_dtHw = 0;
    if (!s_dspThread) return;
    s_dt.w.kick = DtKick;
    s_dt.w.yield = (s_dspThread == 1 && s_dspYieldSmt) ? DtYieldSmt : PtYield;
    s_dt.w.user = &s_dt;
    s_dt.w.clock = MftbClock;
    s_dt.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!s_dt.wake || cx_dsp_worker_begin(&s_sys, &s_dt.w, s_dspLatency, s_dspWindow)) goto fail;
    s_dt.thread = CreateThread(NULL, 256 * 1024, DtMain, &s_dt, CREATE_SUSPENDED, NULL);
    if (!s_dt.thread)
    {
        cx_dsp_worker_end(&s_sys);
        goto fail;
    }
    XSetThreadProcessor(s_dt.thread, s_dspThread);
    s_dtHw = s_dspThread;
    ResumeThread(s_dt.thread);
    CX_INFO("[dsp] DSP thread on hardware thread %d, answers %u cycles after the mail, on multiples of %u", s_dspThread,
            s_dt.w.latency, s_dt.w.window);
    return;
fail:
    if (s_dt.wake) CloseHandle(s_dt.wake);
    s_dt.wake = NULL;
    CX_WARN("[dsp] no DSP thread: the CPU thread runs the microcode");
}

static void DtStop(void)
{
    if (!s_dt.thread) return;
    cx_dsp_worker_end(&s_sys);
    s_dt.quit = 1;
    SetEvent(s_dt.wake);
    WaitForSingleObject(s_dt.thread, INFINITE);
    CloseHandle(s_dt.thread);
    CloseHandle(s_dt.wake);
    s_dt.thread = s_dt.wake = NULL;
}

static struct
{
    HANDLE thread[2], wake[2];
    volatile LONG quit, faults;
} s_tt;
static int s_thpThread = 5, s_thpThread2 = 0;

static void TtKick(void *)
{
    SetEvent(s_tt.wake[0]);
    if (s_tt.wake[1]) SetEvent(s_tt.wake[1]);
}
static void TtYield(void *) { Sleep(0); }

static int TtRun(u32 w)
{
    __try
    {
        return cx_thp_worker_run(w);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (InterlockedIncrement(&s_tt.faults) < 4) CX_ERROR("[thp] exception in the movie decode thread");
        return 0;
    }
}

static DWORD WINAPI TtMain(LPVOID arg)
{
    u32 w = (u32)(uintptr_t)arg;
    while (!s_tt.quit)
        if (!TtRun(w)) WaitForSingleObject(s_tt.wake[w], 2);
    return 0;
}

static void TtStart(void)
{
    memset(&s_tt, 0, sizeof(s_tt));
    if (!s_thpThread || !s_sys.gpu.ring) return;
    {
        int n = s_thpThread2 ? 2 : 1, k, hw[2];
        hw[0] = s_thpThread;
        hw[1] = s_thpThread2;
        for (k = 0; k < n; k++)
        {
            s_tt.wake[k] = CreateEvent(NULL, FALSE, FALSE, NULL);
            if (s_tt.wake[k]) s_tt.thread[k] = CreateThread(NULL, 256 * 1024, TtMain, (LPVOID)(uintptr_t)k, CREATE_SUSPENDED, NULL);
            if (!s_tt.thread[k])
            {
                if (s_tt.wake[k]) CloseHandle(s_tt.wake[k]);
                s_tt.wake[k] = NULL;
                break;
            }
            XSetThreadProcessor(s_tt.thread[k], hw[k]);
            SetThreadPriority(s_tt.thread[k], THREAD_PRIORITY_BELOW_NORMAL);
        }
        if (!k) return;
        cx_thp_worker_begin(TtKick, TtYield, NULL, (u32)k);
        for (n = 0; n < k; n++) ResumeThread(s_tt.thread[n]);
        CX_INFO("[thp] movie frames decoded on %d worker thread(s), hardware threads %d%s", k, hw[0], k > 1 ? " and the second one" : "");
    }
}

static void TtStop(void)
{
    int k;
    if (!s_tt.thread[0]) return;
    cx_gpu_ring_sync(&s_sys);
    cx_thp_flush();
    cx_thp_worker_end();
    s_tt.quit = 1;
    for (k = 0; k < 2; k++)
        if (s_tt.thread[k])
        {
            SetEvent(s_tt.wake[k]);
            WaitForSingleObject(s_tt.thread[k], INFINITE);
            CloseHandle(s_tt.thread[k]);
            CloseHandle(s_tt.wake[k]);
            s_tt.thread[k] = s_tt.wake[k] = NULL;
        }
}

static void RtStop(IDirect3DDevice9 *dev)
{
    PtStop();
    if (!s_rt.thread) return;
    if (g_xbExitStep) g_xbExitStep("render thread: last commands");
    cx_gpu_ring_sync(&s_sys);
    s_rt.quit = 1;
    SetEvent(s_rt.wake);
    if (g_xbExitStep) g_xbExitStep("render thread: end");
    WaitForSingleObject(s_rt.thread, INFINITE);
    if (g_xbExitStep) g_xbExitStep("Direct3D thread: end");
    Rt2Stop();
    CloseHandle(s_rt.thread);
    CloseHandle(s_rt.wake);
    CloseHandle(s_rt.resume);
    s_rt.thread = s_rt.wake = s_rt.resume = NULL;
    dev->AcquireThreadOwnership();
    cx_gpu_split_end(&s_sys);
}

static struct
{
    int hot, cold, dspMoved;
    u32 spinHome;
    double onAt, offAt, holdUntil, minOn;
    u64 lastFront, lastBack, lastWait, lastPe;
} s_r2;

static void Render2Dsp(int on)
{
    if (!s_dt.thread || s_dtHw != s_render2Thread || on == s_r2.dspMoved) return;
    if (on) s_r2.spinHome = s_spinTicks;
    XSetThreadProcessor(s_dt.thread, on ? 1 : s_dtHw);
    s_dt.w.yield = (on && s_dspYieldSmt) ? DtYieldSmt : PtYield;
    s_spinTicks = on ? 0 : s_r2.spinHome;
    s_r2.dspMoved = on;
}

static void Render2Reset(void)
{
    memset(&s_r2, 0, sizeof(s_r2));
    s_r2.minOn = 10.0;
}

static void Render2Auto(double secs, double dt, double speed, double presentWait)
{
    u64 front, back, wait;
    double unit = dt * 49.875e6, fb, bb, sw = 0.0, pe;
    if (!s_q2.thread || s_render2 != 2 || dt <= 0.0) return;
    pe = (double)(g_cxPeSyncDrain - s_r2.lastPe) / unit * 100.0;
    s_r2.lastPe = g_cxPeSyncDrain;
    if (s_rt.gx)
    {
        static XbGxStats gs;
        xb_gx_stats(s_rt.gx, &gs, 0);
        sw = (double)gs.tSwap / unit;
    }
    front = s_rt.ring.rs->gpu.ticksParse;
    back = s_q2.ticksBusy;
    wait = s_q2.waitTicks;
    fb = (double)((front - s_r2.lastFront) - (wait - s_r2.lastWait)) / unit;
    bb = (double)(back - s_r2.lastBack) / unit;
    s_r2.lastFront = front;
    s_r2.lastBack = back;
    s_r2.lastWait = wait;
    if (!s_q2.want)
    {
        if (!s_q2.active) Render2Dsp(0);
        s_r2.hot = speed < 98.0 && fb < 1.5 && pe < 150.0 &&
                   ((presentWait > 5.0 && fb - sw > 0.85) || (pe > 10.0 && fb - sw > 0.5)) ? s_r2.hot + 1 : 0;
        if (s_r2.hot >= 2 && secs >= s_r2.holdUntil)
        {
            if (s_r2.offAt > 0.0 && secs - s_r2.offAt < 30.0) s_r2.minOn = s_r2.minOn * 2.0 > 300.0 ? 300.0 : s_r2.minOn * 2.0;
            else s_r2.minOn = 10.0;
            s_r2.onAt = secs;
            s_r2.hot = s_r2.cold = 0;
            Render2Dsp(1);
            s_q2.want = 1;
            CX_INFO("[render2] on at %.1f s: the CPU waited %.1f%% for presents and %.1f%% in PE syncs, render thread busy %.0f%% "
                    "(%.0f%% in Present; at least %.0f s)", secs, presentWait, pe, fb * 100.0, sw * 100.0, s_r2.minOn);
        }
    }
    else
    {
        s_r2.cold = s_q2.active && presentWait < 1.0 && pe < 2.0 && speed < 99.0 && fb + bb < 1.05 && !(s_rtSkipAuto && g_cxRtSkip) ? s_r2.cold + 1 : 0;
        if (s_r2.cold >= 3 && secs - s_r2.onAt >= s_r2.minOn)
        {
            s_q2.want = 0;
            s_r2.offAt = secs;
            s_r2.holdUntil = secs + 5.0;
            s_r2.hot = s_r2.cold = 0;
            CX_INFO("[render2] off at %.1f s: the CPU is the limit (render thread %.0f%% + Direct3D thread %.0f%%)",
                    secs, fb * 100.0, bb * 100.0);
        }
    }
}

static struct
{
    int hot, cold, r2;
    double onAt, offAt, holdUntil, minOn;
    u64 lastFront, lastBack, lastWait, lastPe;
} s_rsa;

static void RtSkipAutoReset(void)
{
    memset(&s_rsa, 0, sizeof(s_rsa));
    s_rsa.minOn = 10.0;
}

static void RtSkipAuto(double secs, double dt, double speed, double presentWait)
{
    u64 front, back, wait;
    double unit = dt * 49.875e6, fb, bb, sw = 0.0, pe, load;
    int r2 = s_q2.thread && s_q2.active;
    if (!s_rtSkipAuto || dt <= 0.0 || !s_rt.thread) return;
    pe = (double)(g_cxPeSyncDrain - s_rsa.lastPe) / unit * 100.0;
    s_rsa.lastPe = g_cxPeSyncDrain;
    if (s_rt.gx)
    {
        static XbGxStats gs;
        xb_gx_stats(s_rt.gx, &gs, 0);
        sw = (double)gs.tSwap / unit;
    }
    front = s_rt.ring.rs->gpu.ticksParse;
    back = s_q2.ticksBusy;
    wait = s_q2.waitTicks;
    fb = (double)((front - s_rsa.lastFront) - (wait - s_rsa.lastWait)) / unit;
    bb = (double)(back - s_rsa.lastBack) / unit;
    s_rsa.lastFront = front;
    s_rsa.lastBack = back;
    s_rsa.lastWait = wait;
    load = r2 ? (fb > bb - sw ? fb : bb - sw) : fb - sw;
    if (r2 != s_rsa.r2)
    {
        s_rsa.r2 = r2;
        s_rsa.hot = s_rsa.cold = 0;
        return;
    }
    if (!g_cxRtSkip)
    {
        s_rsa.hot = speed < 98.0 && (r2 || !s_q2.thread || s_render2 != 2 || s_r2.hot == 0) &&
                    ((presentWait > 5.0 && load > 0.85) || (pe > 10.0 && load > 0.5)) ? s_rsa.hot + 1 : 0;
        if (s_rsa.hot >= 3 && secs >= s_rsa.holdUntil)
        {
            if (s_rsa.offAt > 0.0 && secs - s_rsa.offAt < 30.0) s_rsa.minOn = s_rsa.minOn * 2.0 > 300.0 ? 300.0 : s_rsa.minOn * 2.0;
            else s_rsa.minOn = 10.0;
            s_rsa.onAt = secs;
            s_rsa.hot = s_rsa.cold = 0;
            g_cxRtSkip = 1;
            CX_INFO("[rtskip] on at %.1f s: the CPU waited %.1f%% for presents and %.1f%% in PE syncs, render side busy %.0f%% (at least %.0f s)",
                    secs, presentWait, pe, load * 100.0, s_rsa.minOn);
        }
    }
    else
    {
        s_rsa.cold = presentWait < 1.0 && pe < 2.0 && load < 0.45 ? s_rsa.cold + 1 : 0;
        if (s_rsa.cold >= 3 && secs - s_rsa.onAt >= s_rsa.minOn)
        {
            g_cxRtSkip = 0;
            s_rsa.offAt = secs;
            s_rsa.holdUntil = secs + 5.0;
            s_rsa.hot = s_rsa.cold = 0;
            CX_INFO("[rtskip] off at %.1f s: the render side would keep up with every frame (busy %.0f%%)", secs, load * 100.0);
        }
    }
}

static void RtSkipSet(int level, int start)
{
    if (!start && level == s_rtSkip) return;
    s_rtSkip = level;
    if (g_cxDrawFn || g_cxDrawFnPc)
    {
        s_frameSkip = s_frameSkipIni != RTSKIP_UNSET ? s_frameSkipIni : level;
        if (!s_frameSkip) g_cxFrameSkip = 0;
        s_rtSkipOk = 0;
    }
    g_cxRtSkip = level > 0 && s_rtSkipOk ? level : 0;
    s_rtSkipAuto = level < 0 && s_rtSkipOk;
    RtSkipAutoReset();
    if (!start) CX_INFO("[rtskip] the menu asks for %d%s", level, level && (g_cxDrawFn || g_cxDrawFnPc) ? " (the game's draw call)" : level && !s_rtSkipOk ? " (off for this game)" : "");
}

static void CpuClockSet(int level);

static void RtPause(IDirect3DDevice9 *dev)
{
    cx_gpu_ring_special(&s_sys, RT_PAUSE, 0);
    while (!s_rt.paused) Sleep(0);
    dev->AcquireThreadOwnership();
}

static void RtResume(IDirect3DDevice9 *dev)
{
    dev->ReleaseThreadOwnership();
    SetEvent(s_rt.resume);
    while (s_rt.paused) Sleep(0);
}

static int RunSlice(CxSystem *s, u64 cycles)
{
    s_inSlice = 1;
    __try
    {
        cx_system_run(s, cycles);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        s_inSlice = 0;
        return -1;
    }
    s_inSlice = 0;
    return 0;
}

enum { RG_LIST = 0, RG_DASHBOARD, RG_RESET, RG_CONTINUE };
enum { M_RESUME = 0, M_SAVE, M_LOAD, M_SLOT, M_SETTINGS, M_DISC, M_RESET, M_LIST, M_DASHBOARD };
static int s_menuRow[16], s_menuRows;

static void MenuRow(int id, const char *label, const char *value)
{
    UiMenuAdd(&s_menu, label, value);
    s_menuRow[s_menuRows++] = id;
}

static int MenuRowOf(int id)
{
    int k;
    for (k = 0; k < s_menuRows; k++)
        if (s_menuRow[k] == id) return k;
    return 0;
}
enum { ACT_NONE = 0, ACT_SAVE, ACT_LOAD };

static void StatePathOf(int slot, char *out, size_t size)
{
    _snprintf(out, size, "%s:\\states\\%.6s_%d.cxs", s_logDrive, s_sys.gameId, slot);
    out[size - 1] = 0;
}

static void StatePath(char *out, size_t size)
{
    StatePathOf(s_stateSlot, out, size);
}

static int StateExists(int slot)
{
    char path[96];
    StatePathOf(slot, path, sizeof(path));
    return GetFileAttributesA(path) != (DWORD)-1;
}

static void BuildGameMenu(void)
{
    char slot[96], disc[48];
    int saved = StateExists(s_stateSlot);
    UiMenuClear(&s_menu, Tr(T_PAUSED), Tr(T_FOOT_PAUSED));
    s_menuRows = 0;
    MenuRow(M_RESUME, Tr(T_RESUME), "");
    MenuRow(M_SAVE, Tr(T_SAVE_STATE), "");
    MenuRow(M_LOAD, Tr(T_LOAD_STATE), saved ? "" : Tr(T_EMPTY));
    _snprintf(slot, sizeof(slot), "< %d \xC2\xB7 %s >", s_stateSlot, Tr(saved ? T_SAVED : T_EMPTY));
    slot[sizeof(slot) - 1] = 0;
    MenuRow(M_SLOT, Tr(T_STATE_SLOT), slot);
    MenuRow(M_SETTINGS, Tr(T_SETTINGS), "");
    if (cx_di_disc_count() > 1)
    {
        _snprintf(disc, sizeof(disc), Tr(T_DISC_N), cx_di_disc_index() + 1);
        disc[sizeof(disc) - 1] = 0;
        MenuRow(M_DISC, Tr(T_CHANGE_DISC), disc);
    }
    MenuRow(M_RESET, Tr(T_RESET_GAME), "");
    MenuRow(M_LIST, Tr(T_BACK_TO_GAMES), "");
    MenuRow(M_DASHBOARD, Tr(T_QUIT_DASHBOARD), "");
}

static int GameMenu(IDirect3DDevice9 *dev, XbGx *gx, int split, Config *c, int *action)
{
    UiInput in;
    int settings = 0, result = -1;
    *action = ACT_NONE;
    if (split) RtPause(dev);
    BuildGameMenu();
    UiInputInit(&in);
    s_menuOpen = 1;
    s_aboutOpen = 0;
    while (result < 0)
    {
        WORD down = UiInputPoll(&in);
        if (s_aboutOpen)
        {
            if (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_X)) s_aboutOpen = 0;
        }
        else if (settings)
        {
            int r = SettingsInput(&s_menu, c, 1, down);
            if (r == SET_CHANGED)
            {
                s_cfg.logMode = c->logMode;
                s_cfg.listView = c->listView;
                ApplyConfig(c);
                RtSkipSet(c->rtSkip, 0);
                CpuClockSet(c->cpuClock);
            }
            else if (r == SET_ART_ALL) Osd(T_GETTING_ART, 0);
            else if (r == SET_SAVE_ALL || r == SET_SAVE_GAME)
            {
                int ok;
                if (r == SET_SAVE_ALL)
                {
                    s_cfg = *c;
                    int rt = c->rtSkip;
                    if (s_rtSkipAutoGame && rt < 0) c->rtSkip = 0;
                    ok = ConfigWriteMenuKeys(c, s_settingsPath, 1);
                    s_cfg.rtSkip = c->rtSkip;
                    c->rtSkip = rt;
                }
                else
                    ok = ConfigWriteMenuKeys(c, s_profilePath, 0);
                Osd(ok ? (r == SET_SAVE_ALL ? T_SAVED_ALL : T_SAVED_GAME) : T_SETTINGS_WRITE_FAILED, 0);
            }
            if (r == SET_BACK || r == SET_SAVE_ALL || r == SET_SAVE_GAME)
            {
                settings = 0;
                BuildGameMenu();
                s_menu.sel = MenuRowOf(M_SETTINGS);
            }
        }
        else
        {
            int sel;
            UiMenuNavigate(&s_menu, down);
            sel = s_menu.sel >= 0 && s_menu.sel < s_menuRows ? s_menuRow[s_menu.sel] : M_RESUME;
            if (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START)) result = RG_CONTINUE;
            else if (down & XINPUT_GAMEPAD_X) s_aboutOpen = 1;
            else if (sel == M_SLOT && (down & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_A)))
            {
                s_stateSlot += (down & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : 1;
                if (s_stateSlot < 1) s_stateSlot = 9;
                if (s_stateSlot > 9) s_stateSlot = 1;
                BuildGameMenu();
                s_menu.sel = MenuRowOf(M_SLOT);
            }
            else if (down & XINPUT_GAMEPAD_A)
            {
                switch (sel)
                {
                case M_RESUME: result = RG_CONTINUE; break;
                case M_SAVE: *action = ACT_SAVE; result = RG_CONTINUE; break;
                case M_LOAD:
                    if (StateExists(s_stateSlot))
                    {
                        *action = ACT_LOAD;
                        result = RG_CONTINUE;
                    }
                    break;
                case M_SETTINGS: settings = 1; SettingsBuild(&s_menu, c, 1); break;
                case M_DISC:
                    if (!cx_di_change_disc(&s_sys, -1)) result = RG_CONTINUE;
                    break;
                case M_RESET: result = RG_RESET; break;
                case M_LIST: result = RG_LIST; break;
                case M_DASHBOARD: result = RG_DASHBOARD; break;
                }
            }
        }
        if (gx) xb_gx_present(gx, cx_vi_xfb_top(&s_sys), GameOverlay, NULL);
        else
        {
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
            GameOverlay(NULL);
            dev->Present(NULL, NULL, NULL, NULL);
        }
        Sleep(16);
    }
    s_menuOpen = 0;
    s_aboutOpen = 0;
    if (split) RtResume(dev);
    return result;
}

static void StateCopiesToRam(XbGx *gx)
{
    if (s_rt.thread) cx_gpu_ring_special(&s_sys, RT_COPIES, 0);
    else if (gx) xb_gx_copies_to_ram(gx);
}

static struct
{
    HANDLE thread, wake;
    int want;
    int hw;
    int enabled;
} s_c2;

static void C2Yield(void *) { YieldProcessor(); }
static void C2Idle(void *) { WaitForSingleObject(s_c2.wake, 2); }
static void C2Wake(void *) { SetEvent(s_c2.wake); }

static DWORD WINAPI C2Main(LPVOID)
{
    __try
    {
        cx_core2_worker();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        CX_ERROR("[core2] exception on core B's thread");
    }
    return 0;
}

static void Core2Start(void)
{
    CxCore2Config cfg;
    CxCore2Platform plat;
    if (!s_c2.want || g_cxCore2On) return;
    if (!cx_core2_config_for(s_sys.gameId, &cfg))
    {
        s_c2.want = 0;
        return;
    }
    if (!cx_core2_code_ok(&s_sys)) return;
    s_c2.want = 0;
    memset(&plat, 0, sizeof(plat));
    plat.yield = C2Yield;
    plat.idle = C2Idle;
    plat.wake = C2Wake;
    plat.execMem = s_core2Mem;
    plat.execSize = CORE2_BYTES;
    plat.flushIcache = FlushIcache;
    if (!s_c2.wake) s_c2.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!s_c2.wake || cx_core2_begin(&s_sys, &cfg, &plat)) return;
    s_c2.thread = CreateThread(NULL, 256 * 1024, C2Main, NULL, CREATE_SUSPENDED, NULL);
    if (!s_c2.thread)
    {
        cx_core2_end();
        return;
    }
    XSetThreadProcessor(s_c2.thread, s_c2.hw);
    ResumeThread(s_c2.thread);
    CX_INFO("[core2] core B on hardware thread %d", s_c2.hw);
}

static void Core2Stop(int again)
{
    if (g_cxCore2On)
    {
        cx_core2_end();
        if (s_c2.thread)
        {
            WaitForSingleObject(s_c2.thread, INFINITE);
            CloseHandle(s_c2.thread);
            s_c2.thread = NULL;
        }
    }
    s_c2.want = again && s_c2.enabled;
}

static struct
{
    HANDLE thread, wake;
    int want;
    int hw;
    int enabled;
    int verify, step, pump, log, hleB, jitB;
} s_sp;

static struct
{
    HANDLE thread;
    volatile LONG quit;
    u8 *mem;
    u32 bytes, duty;
} s_l2;

static DWORD WINAPI L2Main(LPVOID)
{
    u32 x = 12345, n = 0, sum = 0;
    while (!s_l2.quit)
    {
        u32 k;
        for (k = 0; k < 4096; k++)
        {
            x = x * 1664525u + 1013904223u;
            sum += s_l2.mem[((x >> 7) % (s_l2.bytes >> 7)) << 7];
        }
        if (s_l2.duty < 100 && (++n % 100) >= s_l2.duty) Sleep(1);
    }
    return sum;
}

static void L2Start(void)
{
    int kb = IniInt("game:\\harissacube.ini", "l2stress", 0);
    if (kb <= 0 || s_l2.thread) return;
    s_l2.bytes = (u32)kb << 10;
    s_l2.duty = (u32)IniInt("game:\\harissacube.ini", "l2stressduty", 100);
    s_l2.mem = (u8 *)cx_big_alloc(s_l2.bytes);
    if (!s_l2.mem) return;
    memset(s_l2.mem, 1, s_l2.bytes);
    s_l2.quit = 0;
    s_l2.thread = CreateThread(NULL, 65536, L2Main, NULL, CREATE_SUSPENDED, NULL);
    if (!s_l2.thread) return;
    XSetThreadProcessor(s_l2.thread, (DWORD)IniInt("game:\\harissacube.ini", "l2stressthread", 4));
    ResumeThread(s_l2.thread);
    CX_INFO("[test] l2stress: a thread reading %d KB of memory line by line", kb);
}

static void L2Stop(void)
{
    if (!s_l2.thread) return;
    s_l2.quit = 1;
    WaitForSingleObject(s_l2.thread, INFINITE);
    CloseHandle(s_l2.thread);
    s_l2.thread = NULL;
    cx_big_free(s_l2.mem);
    s_l2.mem = NULL;
}

static void SpYield(void *) { YieldProcessor(); }
static void SpIdle(void *) { WaitForSingleObject(s_sp.wake, 2); }
static void SpWake(void *) { SetEvent(s_sp.wake); }

static DWORD WINAPI SpMain(LPVOID)
{
    __try
    {
        cx_split_worker();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        CX_ERROR("[split] exception on the second CPU's thread: split off");
        cx_split_worker_lost();
    }
    return 0;
}

static void SplitStart(void)
{
    CxSplitConfig cfg;
    CxSplitPlatform plat;
    if (!s_sp.want || g_cxSplitOn) return;
    if (g_cxCore2On || !s_sys.jit || !cx_split_config_for(s_sys.gameId, &cfg))
    {
        s_sp.want = 0;
        return;
    }
    if (!cx_split_code_ok(&s_sys)) return;
    s_sp.want = 0;
    memset(&plat, 0, sizeof(plat));
    plat.yield = SpYield;
    plat.idle = SpIdle;
    plat.wake = SpWake;
    if (s_sp.jitB)
    {
        plat.execMem = s_core2Mem;
        plat.execSize = SPLIT_BYTES;
        plat.flushIcache = FlushIcache;
    }
    plat.clock = MftbClock;
    plat.pumpCycles = (u32)s_sp.pump;
    plat.verify = s_sp.verify;
    plat.hleMaskB = (u32)s_sp.hleB;
    plat.fastMem = IniInt("game:\\harissacube.ini", "splitfastmem", 1);
    plat.passStat = IniInt("game:\\harissacube.ini", "splitpassstat", 0);
    plat.passes = (u32)IniInt("game:\\harissacube.ini", "splitpasses", 0);
    {
        int st = IniInt("game:\\harissacube.ini", "splitstage", 1);
        plat.noStage = st == 0 ? 1 : st == 2 ? 2 : 0;
    }
    plat.syncSleep = IniInt("game:\\harissacube.ini", "splitsyncsleep", 0);
    plat.logMerge = (u32)s_sp.log;
    plat.streamKb = (u32)IniInt("game:\\harissacube.ini", "splitstreamkb", 0);
    plat.freshEvery = (u32)IniInt("game:\\harissacube.ini", "splitfresh", 0);
    plat.noLate = !IniInt("game:\\harissacube.ini", "splitlate", 1);
    plat.noMem = !IniInt("game:\\harissacube.ini", "splitmem", 1);
    plat.stepForks = s_sp.step;
    if (!s_sp.wake) s_sp.wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!s_sp.wake || cx_split_begin(&s_sys, &cfg, &plat)) return;
    s_sp.thread = CreateThread(NULL, 256 * 1024, SpMain, NULL, CREATE_SUSPENDED, NULL);
    if (!s_sp.thread)
    {
        cx_split_end();
        return;
    }
    XSetThreadProcessor(s_sp.thread, s_sp.hw);
    ResumeThread(s_sp.thread);
    CX_INFO("[split] the second CPU on hardware thread %d", s_sp.hw);
}

static void SplitStop(int again)
{
    if (g_cxSplitOn)
    {
        cx_split_end();
        if (s_sp.thread)
        {
            WaitForSingleObject(s_sp.thread, INFINITE);
            CloseHandle(s_sp.thread);
            s_sp.thread = NULL;
        }
    }
    s_sp.want = again && s_sp.enabled;
}

static void CpuClockSet(int level)
{
    int pct = level > 0 ? level : 100;
    if (level == s_cpuClockRow) return;
    s_cpuClockRow = level;
    if (s_sp.enabled)
    {
        CX_INFO("[run] CPU clock row: %d%% (0 = Auto) from the game's next start (split mode)", level);
        return;
    }
    s_slowCpu = level > 0 ? 0 : s_slowCpuGame;
    s_slowCpuFit = level > 0 ? 0 : s_slowCpuFitGame;
    s_slowCpuFitNew = 1;
    cx_system_set_clock(&s_sys, (u32)pct);
    CX_INFO("[run] CPU clock row: %s, the emulated CPU at %u%%%s", level > 0 ? "fixed" : "Auto", g_cxClockPct,
            s_slowCpu ? " (slow CPU mode on)" : "");
}

static int SplitReadyToSave(void)
{
    if (!g_cxSplitOn) return 1;
    cx_split_pause(1);
    if (!cx_split_idle()) return 0;
    SplitStop(1);
    return 1;
}

static int StateSave(const char *path)
{
    u32 pct = g_cxClockPct;
    int r;
    cx_system_set_clock(&s_sys, 100);
    r = cx_state_save(&s_sys, path);
    cx_system_set_clock(&s_sys, pct);
    return r;
}

static int StateLoad(const char *path)
{
    u32 pct = g_cxClockPct;
    int r;
    cx_system_set_clock(&s_sys, 100);
    r = cx_state_load(&s_sys, path);
    cx_system_set_clock(&s_sys, pct);
    return r;
}

static void SaveStateNow(void)
{
    char path[96];
    _snprintf(path, sizeof(path), "%s:\\states", s_logDrive);
    path[sizeof(path) - 1] = 0;
    CreateDirectoryA(path, NULL);
    StatePath(path, sizeof(path));
    StateCopiesToRam(s_rt.gx);
    Core2Stop(1);
    SplitStop(1);
    Osd(StateSave(path) ? T_STATE_WRITE_FAILED : T_STATE_SAVED, s_stateSlot);
}

static void LoadStateNow(void)
{
    char path[96];
    StatePath(path, sizeof(path));
    if (GetFileAttributesA(path) == (DWORD)-1) Osd(T_NO_STATE, s_stateSlot);
    else
    {
        Core2Stop(1);
        SplitStop(1);
        Osd(StateLoad(path) ? T_STATE_LOAD_FAILED : T_STATE_LOADED, s_stateSlot);
    }
}

void CachePath(char *path, size_t n, const char *name)
{
    DrivePath("cache", path, n, name);
}

static void DrivePath(const char *folder, char *path, size_t n, const char *name)
{
    char dir[32], old[160];
    size_t k, len;
    _snprintf(dir, sizeof(dir), "%s:\\%s", s_logDrive, folder);
    dir[sizeof(dir) - 1] = 0;
    CreateDirectoryA(dir, NULL);
    _snprintf(path, n, "%s\\%s", dir, name);
    path[n - 1] = 0;
    len = strlen(path);
    for (k = strlen(dir) + 1; k < len; k++)
        if (path[k] == '\\')
        {
            path[k] = 0;
            CreateDirectoryA(path, NULL);
            path[k] = '\\';
        }
    _snprintf(old, sizeof(old), "%s:\\%s", s_logDrive, name);
    old[sizeof(old) - 1] = 0;
    if (GetFileAttributesA(old) != 0xFFFFFFFFu && GetFileAttributesA(path) == 0xFFFFFFFFu)
    {
        if (MoveFileA(old, path)) CX_INFO("[files] %s moved to %s", old, path);
    }
}

#define SAFE_BUILD __DATE__ " " __TIME__
static int s_safeLevel;
static int s_safeStage = -1;
static int s_safeDeaths, s_safeKnown, s_safeNote, s_crashTest, s_crashKind;
static char s_safeId[8];
static HANDLE s_safeListener;

static int SafeLoad(const char *name, char *buf, int n)
{
    char path[96];
    HANDLE h;
    DWORD got = 0;
    _snprintf(path, sizeof(path), "%s:\\cache\\%s", s_logDrive, name);
    path[sizeof(path) - 1] = 0;
    buf[0] = 0;
    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(h, buf, (DWORD)n - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    buf[got] = 0;
    return (int)got;
}

static int SafeStore(const char *name, const char *text)
{
    char path[96];
    HANDLE h;
    DWORD put = 0;
    _snprintf(path, sizeof(path), "%s:\\cache", s_logDrive);
    path[sizeof(path) - 1] = 0;
    CreateDirectoryA(path, NULL);
    _snprintf(path, sizeof(path), "%s:\\cache\\%s", s_logDrive, name);
    path[sizeof(path) - 1] = 0;
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    WriteFile(h, text, (DWORD)strlen(text), &put, NULL);
    CloseHandle(h);
    return put == strlen(text) ? 0 : -1;
}

static void SafeMark(int stage)
{
    char text[128];
    _snprintf(text, sizeof(text), "%s\n%s %d %d %d\n", SAFE_BUILD, s_safeId, s_safeLevel, stage, s_safeDeaths);
    text[sizeof(text) - 1] = 0;
    s_safeStage = SafeStore("lastrun.txt", text) ? -1 : stage;
}

static int SafeKnown(const char *id, char *file, int fileSize)
{
    int own = 0, others = 0, wide = 2;
    char *p;
    if (SafeLoad("safestart.txt", file, fileSize) <= 0 || strncmp(file, SAFE_BUILD "\n", strlen(SAFE_BUILD) + 1))
    {
        file[0] = 0;
        return 0;
    }
    for (p = strchr(file, '\n'); p && p[1]; p = strchr(p + 1, '\n'))
    {
        char gid[8];
        int level = 0;
        if (sscanf(p + 1, "%6s %d", gid, &level) != 2 || level < 1 || level > 2) continue;
        if (!strcmp(gid, id)) own = level;
        else
        {
            others++;
            if (level < wide) wide = level;
        }
    }
    if (others + (own ? 1 : 0) >= 2 && wide > own && !own) own = wide;
    return own;
}

static int SafeBegin(const char *gameId, int useJit)
{
    char buf[512];
    s_safeStage = -1;
    s_safeLevel = s_safeDeaths = s_safeNote = 0;
    s_crashTest = IniInt("game:\\harissacube.ini", "crashtest", 0);
    s_crashKind = IniInt("game:\\harissacube.ini", "crashkind", 0);
    if (!gameId || !gameId[0] || !useJit || !IniInt("game:\\harissacube.ini", "autofix", 1)) return 0;
    if (IniInt("game:\\harissacube.ini", "autorun", 0) && !s_crashTest) return 0;
    strncpy(s_safeId, gameId, 6);
    s_safeId[6] = 0;
    s_safeLevel = s_safeKnown = SafeKnown(s_safeId, buf, sizeof(buf));
    if (SafeLoad("lastrun.txt", buf, sizeof(buf)) > 0 && !strncmp(buf, SAFE_BUILD "\n", strlen(SAFE_BUILD) + 1))
    {
        char gid[8];
        int level = 0, stage = 0, deaths = 0;
        if (sscanf(buf + strlen(SAFE_BUILD) + 1, "%6s %d %d %d", gid, &level, &stage, &deaths) == 4 && !strcmp(gid, s_safeId) &&
            stage == 0 && level >= 0 && level <= 2)
        {
            s_safeDeaths = (level >= s_safeLevel ? deaths : 0) + 1;
            if (level > s_safeLevel) s_safeLevel = level;
            CX_WARN("[doctor] the last start of %s did not end and lived less than 20 s (mode %d: %d in a row)", s_safeId, level,
                    s_safeDeaths);
            if (s_safeDeaths >= 2 && s_safeLevel < 2)
            {
                s_safeLevel++;
                s_safeDeaths = 0;
            }
        }
    }
    if (s_safeLevel)
    {
        CX_WARN("[doctor] safe start for %s: %s (starts that did not end; delete cache\\safestart.txt to try the normal mode "
                "again, autofix=0 ignores it)", s_safeId, s_safeLevel == 1 ? "no fast memory window" : "interpreter");
        s_safeNote = 1;
    }
    SafeMark(0);
    if (s_safeStage == 0 && !s_safeListener) s_safeListener = XNotifyCreateListener(XNOTIFY_SYSTEM);
    return s_safeLevel;
}

static int SafeTick(double secs, int usesWindow, int usesJit)
{
    if (s_crashTest && secs >= (s_crashTest > 0 ? s_crashTest : -s_crashTest) && (s_crashTest > 0 ? usesWindow : usesJit))
    {
        if (s_crashKind == 1)
        {
            CX_WARN("[doctor] crashtest: an emulator error simulated here (%.0f s)", secs);
            return 1;
        }
        CX_WARN("[doctor] crashtest: the title ends here without a clean exit (%.0f s)", secs);
        Sleep(700);
        XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
    }
    if (s_safeStage != 0) return 0;
    if (s_safeListener)
    {
        DWORD id = 0;
        ULONG_PTR param = 0;
        if (XNotifyGetNext(s_safeListener, XN_SYS_UI, &id, &param) && param)
        {
            SafeMark(2);
            return 0;
        }
    }
    if (secs < 20) return 0;
    SafeMark(1);
    if (s_safeLevel > s_safeKnown)
    {
        char file[512], line[24];
        SafeKnown(s_safeId, file, sizeof(file) - 48);
        if (!file[0]) strcpy(file, SAFE_BUILD "\n");
        _snprintf(line, sizeof(line), "%s %d\n", s_safeId, s_safeLevel);
        line[sizeof(line) - 1] = 0;
        strcat(file, line);
        SafeStore("safestart.txt", file);
        CX_WARN("[doctor] safe start: %s lives in mode %d: kept in cache\\safestart.txt", s_safeId, s_safeLevel);
    }
    return 0;
}

static void SafeEnd(void)
{
    char path[96];
    if (s_safeStage < 0) return;
    _snprintf(path, sizeof(path), "%s:\\cache\\lastrun.txt", s_logDrive);
    path[sizeof(path) - 1] = 0;
    DeleteFileA(path);
    s_safeStage = -1;
}

static int s_fmLearnFile = 1;

static void FmLearnPath(char *path, size_t n, const char *gameId)
{
    char name[32];
    _snprintf(name, sizeof(name), "fastmem_%.6s.bin", gameId ? gameId : "none");
    name[sizeof(name) - 1] = 0;
    CachePath(path, n, name);
}

static u32 FmLearnLoad(CxJit *j, const char *gameId)
{
    static u32 pcs[16384];
    char path[64];
    FILE *f;
    u32 n;
    FmLearnPath(path, sizeof(path), gameId);
    f = fopen(path, "rb");
    if (!f) return 0;
    n = (u32)fread(pcs, 4, sizeof(pcs) / 4, f);
    fclose(f);
    if (j)
    {
        cx_jit_fm_import(j, pcs, n);
        CX_INFO("[jit] fastmem: %u hardware sites known from %s", n, path);
    }
    return n;
}

static void FmLearnSave(CxJit *j, const char *gameId)
{
    static u32 pcs[16384];
    char path[64];
    FILE *f;
    u32 n;
    if (!j || !j->fmLearnNew) return;
    n = cx_jit_fm_export(j, pcs, sizeof(pcs) / 4);
    FmLearnPath(path, sizeof(path), gameId);
    f = fopen(path, "wb");
    if (!f) return;
    fwrite(pcs, 4, n, f);
    fclose(f);
    CX_INFO("[jit] fastmem: %u hardware sites written to %s", n, path);
}

static void MemLog(const char *when)
{
    MEMORYSTATUS ms;
    GlobalMemoryStatus(&ms);
    CX_INFO("[mem] %s: %u MB free of %u MB", when, (unsigned)(ms.dwAvailPhys >> 20), (unsigned)(ms.dwTotalPhys >> 20));
}

#define EXIT_HANG_MS 20000
static HANDLE s_exitFile = INVALID_HANDLE_VALUE;
static const char *volatile s_exitStep;
static volatile DWORD s_exitTick;
static const u32 *volatile s_exitSp;
static volatile LONG s_exitWatch;
static int s_exitHangTest;

static void ExitHangWrite(const char *text)
{
    char path[64];
    HANDLE f;
    DWORD n;
    CachePath(path, sizeof(path), "exit_hang.txt");
    f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(f, NULL) > 32768) SetEndOfFile(f);
    SetFilePointer(f, 0, NULL, FILE_END);
    WriteFile(f, text, (DWORD)strlen(text), &n, NULL);
    FlushFileBuffers(f);
    CloseHandle(f);
}

static DWORD WINAPI ExitWatchThread(LPVOID)
{
    static char text[2048];
    for (;;)
    {
        const char *step;
        DWORD age;
        Sleep(250);
        step = s_exitStep;
        age = GetTickCount() - s_exitTick;
        if (!step) break;
        if (age < EXIT_HANG_MS || (LONG)age < 0) continue;
        {
            size_t n;
            const u32 *sp = s_exitSp;
            int i, found = 0;
            _snprintf(text, sizeof(text), "KixCube360 %s, %.6s: hung at \"%s\" for %u s; stack:", CX_VERSION_STRING,
                      s_sys.gameId[0] ? s_sys.gameId : "-", step, (unsigned)(age / 1000));
            text[sizeof(text) - 1] = 0;
            n = strlen(text);
            __try
            {
                for (i = 0; sp && i < 4096 && found < 60 && n < sizeof(text) - 32; i++)
                {
                    u32 v = sp[-i];
                    if (v < 0x82000000u || v >= 0x83000000u || (v & 3)) continue;
                    _snprintf(text + n, 16, " %08X", v);
                    n += 9;
                    found++;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            strcpy(text + n, "\r\n");
            ExitHangWrite(text);
        }
        XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
        break;
    }
    InterlockedExchange(&s_exitWatch, 0);
    return 0;
}

static __declspec(noinline) void ExitStep(const char *step)
{
    char line[96];
    DWORD n;
    s_exitSp = (const u32 *)(((uintptr_t)line + sizeof(line)) & ~(uintptr_t)3);
    s_exitTick = GetTickCount();
    s_exitStep = step;
    if (step && !g_cxJobTrace && !g_cxSpanProf && !InterlockedExchange(&s_exitWatch, 1))
    {
        HANDLE t = CreateThread(NULL, 64 * 1024, ExitWatchThread, NULL, CREATE_SUSPENDED, NULL);
        if (t)
        {
            XSetThreadProcessor(t, 5);
            SetThreadPriority(t, THREAD_PRIORITY_HIGHEST);
            ResumeThread(t);
            CloseHandle(t);
        }
        else s_exitWatch = 0;
    }
    if (s_exitFile == INVALID_HANDLE_VALUE)
    {
        char path[64];
        if (!step) return;
        CachePath(path, sizeof(path), "exit_trace.txt");
        s_exitFile = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);
        if (s_exitFile == INVALID_HANDLE_VALUE) return;
        _snprintf(line, sizeof(line), "%s %.6s\r\n", CX_VERSION_STRING, s_sys.gameId[0] ? s_sys.gameId : "-");
        line[sizeof(line) - 1] = 0;
        WriteFile(s_exitFile, line, (DWORD)strlen(line), &n, NULL);
    }
    _snprintf(line, sizeof(line), "%s %u\r\n", step ? step : "done", (unsigned)GetTickCount());
    line[sizeof(line) - 1] = 0;
    WriteFile(s_exitFile, line, (DWORD)strlen(line), &n, NULL);
    FlushFileBuffers(s_exitFile);
    if (!step)
    {
        CloseHandle(s_exitFile);
        s_exitFile = INVALID_HANDLE_VALUE;
    }
}

static void ExitTraceCheck(void)
{
    char path[64], buf[1536], *last, *p;
    DWORD n = 0;
    HANDLE f;
    CachePath(path, sizeof(path), "exit_trace.txt");
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    if (!ReadFile(f, buf, sizeof(buf) - 1, &n, NULL)) n = 0;
    CloseHandle(f);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) n--;
    buf[n] = 0;
    last = strrchr(buf, '\n');
    last = last ? last + 1 : buf;
    if (!strncmp(last, "done ", 5)) return;
    if (!strncmp(last, "dashboard ", 10))
    {
        CX_INFO("[exit] the last session left for the dashboard");
        return;
    }
    CX_WARN("[exit] the last session did not end: it stopped at \"%s\" (cache\\exit_hang.txt)", last);
    ExitHangWrite("the session before this start stopped on its way out: ");
    for (p = buf; *p; p++)
        if (*p == '\r') *p = ';';
        else if (*p == '\n') *p = ' ';
    ExitHangWrite(buf);
    ExitHangWrite("\r\n");
    DeleteFileA(path);
}

static int RunGame(IDirect3DDevice9 *dev, const char *path, const char *title, const char *gameId, int maxSeconds,
                   int jitProf)
{
    Config cfg = s_cfg;
    int useJit, result = RG_LIST, action = ACT_NONE;
    XSetThreadProcessor(GetCurrentThread(), s_cpuThread);
    DWORD backSince = 0;
    DWORD backHeld = 0, backPolled = 0;
    int backUsed = 0, backHinted = 0, menuRequest = 0, leave = 0;
    WORD prevButtons = 0xFFFF;
    CxJitStats prev;
    HANDLE sampler = NULL;
    u64 tb0 = 0, emuQpc = 0;
    char err[128];
    UiInput in;
    LARGE_INTEGER f, t0, t1, tDraw;
    u64 lastCycles = 0, lastFrames = 0;
    double lastSecs = 0, speed = 0, fps = 0, gameFps = 0, gamePps = 0;
    int badgeCpu = 0, badgeRamMb = 0;
    u32 pictures = 0, lastPictures = 0;
    int crashed = 0, fonts, split = 0, saveWait = 0;
    u64 lastXfb = 0, renderTicks = 0;
    u64 lastCopyFrame = 0, lastRamFrame = 0;
    u32 ramRef = 0;
    int ramRefSet = 0, ramTold = 0;
    DWORD runTick0 = GetTickCount(), picTick = 0;
    u32 picCount = 0;
    LONG presentsSent = 0;
    XbGx *gx = NULL;
    LARGE_INTEGER tPresent;
    tPresent.QuadPart = 0;
    CxDisc *d;
    _snprintf(s_profilePath, sizeof(s_profilePath), "%s:\\config\\%.6s.ini", s_logDrive, gameId && gameId[0] ? gameId : "GAME");
    s_profilePath[sizeof(s_profilePath) - 1] = 0;
    g_cfgAutoExt = gameId ? cx_game_profile(gameId)->wiiExt : 0;
    s_wiiWide = 0;
    const u32 *fps30Codes = gameId ? cx_game_profile(gameId)->fps30 : NULL;
    g_cfgFps30Avail = fps30Codes != NULL;
    s_rtSkipAutoGame = gameId && cx_game_profile(gameId)->drawFn && cfg.rtSkip == 0;
    if (s_rtSkipAutoGame) cfg.rtSkip = -1;
    if (ConfigParseFile(&cfg, s_profilePath)) CX_INFO("[run] settings of this game from %s", s_profilePath);
    g_cxWiiMplus = IniInt("game:\\harissacube.ini", "wii_mplus", gameId ? cx_game_profile(gameId)->wiiMplus : 0);
    if (g_cxWiiMplus) cfg.wiiSideways = 0;
    g_cxWiiGyroMap = IniInt("game:\\harissacube.ini", "wii_gyromap", 0);
    g_cxWiiShake = IniInt("game:\\harissacube.ini", "wiishake", 1);
    g_cxWiiTiltDeg = IniInt("game:\\harissacube.ini", "wiitiltdeg", 60);
    if (g_cxWiiTiltDeg < 5) g_cxWiiTiltDeg = 5;
    if (g_cxWiiTiltDeg > 90) g_cxWiiTiltDeg = 90;
    s_wiiTiltIni = IniInt("game:\\harissacube.ini", "wiitilt", 0);
    ConfigNormalize(&cfg);
    if (fps30Codes) CX_INFO("[run] this game has a 30 FPS mode: %s", cfg.fps30 ? "on" : "off");
    ApplyConfig(&cfg);
    useJit = cfg.jit;
    if (IniInt("game:\\harissacube.ini", "forceinterp", 0)) useJit = 0;
    s_padMaps = cfg.padMap;
    s_wiiMaps = cfg.wiiMap;
    s_wiiExt = cfg.wiiExt;
    s_stateSlot = cfg.stateSlot;
    s_fpsText[0] = 0;
    memset(&s_dbg, 0, sizeof(s_dbg));
    s_dbgCur = -1;
    s_osd[0] = 0;
    s_runNote = -1;
    s_gameDead = 0;
    g_cxGameDead = 0;
    d = cx_disc_open(path, err, sizeof(err));
    if (!d)
    {
        CX_ERROR("[run] %s: %s", path, err);
        s_runNote = cx_disc_error_is_cut(err) ? T_GAME_FILE_CUT : T_GAME_OPEN_FAILED;
        return RG_LIST;
    }
    {
        u64 have, need;
        if (cx_gc_files_cut(d, &have, &need))
        {
            CX_ERROR("[run] %s: the image is cut short: %u MB of the %u MB its files need (copy it again)", path, (u32)(have >> 20),
                     (u32)((need + 0xFFFFF) >> 20));
            cx_disc_close(d);
            s_runNote = T_GAME_FILE_CUT;
            return RG_LIST;
        }
    }
    if (SafeBegin(gameId, useJit) >= 2) useJit = 0;
    cx_wii_set_mode(cx_disc_is_wii(d));
    if (g_cxWii)
    {
        _snprintf(g_cxNandRoot, sizeof(g_cxNandRoot), "%s:\\nand", s_logDrive);
        g_cxNandRoot[sizeof(g_cxNandRoot) - 1] = 0;
        g_cxIosLog = IniInt("game:\\harissacube.ini", "ioslog", 0);
        memset(g_cxWiiIn, 0, sizeof(g_cxWiiIn));
        memcpy(g_cxWiiExt, cfg.wiiExt, sizeof(g_cxWiiExt));
        if (g_cxWiiMplus) CX_INFO("[run] Wii MotionPlus plugged in, remotes held upright (the right stick turns the remote)");
    }
    g_menuWiiGame = g_cxWii;
    if (g_cxWii)
    {
        static const struct { const char *code; int wii; } langs[] = { { "en", 1 }, { "de", 2 }, { "fr", 3 }, { "es", 4 } };
        int k;
        s_wiiWide = IniInt("game:\\harissacube.ini", "wiiwide", gameId ? cx_game_profile(gameId)->wiiWide : 0) != 0;
        if (s_wiiWide && !cfg.widescreen) CX_INFO("[run] Wii: 16:9 for this game (it draws black bars of its own in 4:3)");
        g_cxWiiWidescreen = cfg.widescreen || s_wiiWide;
        g_cxWiiE60 = !IniInt("game:\\harissacube.ini", "wii50hz", 0);
        if (!g_cxWiiE60) CX_INFO("[run] Wii: 60 Hz mode off (a European game shows 50 fields a second)");
        g_cxWiiLanguage = 1;
        for (k = 0; k < 4; k++)
            if (!strcmp(cfg.lang, langs[k].code)) g_cxWiiLanguage = langs[k].wii;
        ApplyConfig(&cfg);
        CX_INFO("[run] Wii disc: Wii mode, NAND in %s", g_cxNandRoot);
    }
    {
        int fm = IniInt("game:\\harissacube.ini", "fastmem", -1);
        if (fm < 0) fm = gameId && cx_game_profile(gameId)->noFastmem && !FmLearnLoad(NULL, gameId) ? 0 : 1;
        if (s_safeLevel >= 1) fm = 0;

        if (useJit && !fm) CX_INFO("[jit] fastmem off for this game (profile or fastmem=0): learning its hardware sites");
        {
            int vfm = IniInt("game:\\harissacube.ini", "vmfastmem", -1);
            if (vfm < 0) vfm = gameId ? cx_game_profile(gameId)->vmFastmem : 0;
            g_cxFmMb = vfm && !g_cxWii ? 3u : 2u;
            g_cxFmFold = vfm >= 2 && !g_cxWii;
            s_vmFmLevel = g_cxFmMb == 3 ? vfm : 0;
            g_cxFmAliasEnd = g_cxFmMb == 3 ? (u32)CX_RAM_ALLOC + 0x10000u : 0;
            g_cxFmAlias = 0;
            if (useJit && fm && g_cxFmMb == 3)
                CX_INFO("[jit] fastmem addresses & 0x1FFFFFFF%s (virtual memory faults)", g_cxFmFold ? ", locked cache folded apart" : "");
        }
        cx_bus_use_window(useJit && fm);
    }
    {
        int pct = s_cpuClockIni != CPUCLOCK_UNSET ? s_cpuClockIni : cfg.cpuClock > 0 ? cfg.cpuClock : 100;
        g_cxYieldIdleForce = IniInt("game:\\harissacube.ini", "yieldidle", -1);
        if (IniInt("game:\\harissacube.ini", "yieldauto", 1) == 2) g_cxYieldIdleForce = 0;
        g_cxDolphinDbOff = !IniInt("game:\\harissacube.ini", "dolphindb", 1);
        g_cxIcKeepOff = !IniInt("game:\\harissacube.ini", "ickeep", 1);
        g_cxPatchesOff = !IniInt("game:\\harissacube.ini", "gamepatch", 1);
        g_cxPeSyncForce = IniInt("game:\\harissacube.ini", "pesync", -1);
        g_cxPeMark = IniInt("game:\\harissacube.ini", "pemark", 1);
        g_cxGpuLate = (u32)IniInt("game:\\harissacube.ini", "gpulate", gameId ? (int)cx_game_profile(gameId)->gpuLate : 0);
        g_cxPeTokLog = IniInt("game:\\harissacube.ini", "petoklog", 0);
        {
            char t[96] = "", *q = t;
            IniString("game:\\harissacube.ini", "petokskip", t, sizeof(t));
            g_cxPeTokSkipN = 0;
            while (*q && g_cxPeTokSkipN < 8)
            {
                char *e;
                u32 v = strtoul(q, &e, 16);
                if (e == q) break;
                g_cxPeTokSkip[g_cxPeTokSkipN++] = v;
                q = *e ? e + 1 : e;
            }
        }
        g_cxSearchNoneForce = IniInt("game:\\harissacube.ini", "searchnone", -1);
        g_cxWaitLoopForce = IniInt("game:\\harissacube.ini", "waitloop", -1);
        g_cxBboxForce = IniInt("game:\\harissacube.ini", "bbox", -1);
        s_ramXfb = IniInt("game:\\harissacube.ini", "ramxfb", -1);
        if (s_ramXfb < 0)
        {
            s_ramXfb = gameId ? cx_game_profile(gameId)->ramXfb : 0;
            if (!s_ramXfb && IniInt("game:\\harissacube.ini", "autofix", 1)) s_ramXfb = 2;
        }
        s_slowCpu = IniInt("game:\\harissacube.ini", "slowcpu", -1);
        s_slowCpuFit = 0;
        s_slowCpuFitNew = 1;
        s_slowCpuPatch = 0;
        if (s_slowCpu < 0)
        {
            s_slowCpu = gameId ? cx_game_profile(gameId)->slowCpu : 0;
            s_slowCpuPatch = s_slowCpu && cx_game_profile(gameId)->patches != NULL;
            if (s_slowCpu < 0)
            {
                s_slowCpu = -s_slowCpu;
                s_slowCpuFit = 1;
            }
        }
        s_slowCpuFit = IniInt("game:\\harissacube.ini", "slowcpufit", s_slowCpuFit);
        s_slowCpuGame = s_slowCpu;
        s_slowCpuFitGame = s_slowCpuFit;
        if (s_cpuClockIni != CPUCLOCK_UNSET)
        {
            if (s_cpuClockIni >= 10 && s_cpuClockIni < 100) cfg.cpuClock = s_cpuClockIni;
        }
        else if (cfg.cpuClock > 0)
        {
            if (IniInt("game:\\harissacube.ini", "slowcpu", -1) < 0) s_slowCpu = s_slowCpuFit = 0;
            CX_INFO("[run] CPU clock row: the emulated CPU fixed at %d%% (settings)", cfg.cpuClock);
        }
        s_cpuClockRow = cfg.cpuClock;
        CX_INFO("[run] disc speed: %s (%s)", g_cxDiscSpeed ? "accurate" : "fast", s_discSpeedIni >= 0 ? "harissacube.ini" : "settings");
        if (s_slowCpu)
            CX_INFO("[run] slow CPU mode: the emulated CPU down to %d%% when the emulation falls behind%s", s_slowCpu,
                    s_slowCpuFit ? " (fitted to what the console can run)" : "");
        g_gxVbRing = IniInt("game:\\harissacube.ini", "vbring", -1);
        if (g_gxVbRing < 0) g_gxVbRing = gameId ? cx_game_profile(gameId)->vbRing : 0;
        g_cxGxFetch = IniInt("game:\\harissacube.ini", "gpufetch", 0);
        if (g_cxGxFetch)
        {
            g_cxGpuFlush = 1;
            if (!g_gxVbRing) g_gxVbRing = 1;
        }
        g_cxCardLog = IniInt("game:\\harissacube.ini", "exilog", 0);
        g_cxDiLog = IniInt("game:\\harissacube.ini", "dilog", 0);
        g_cxIcbiLog = IniInt("game:\\harissacube.ini", "icbilog", 0);
        g_cxClockPct = (u32)(pct < 10 ? 10 : pct > 200 ? 200 : pct);
        if (g_cxClockPct != 100) CX_INFO("[run] emulated CPU clock %u%%", g_cxClockPct);
    }
    if (cx_system_init(&s_sys))
    {
        CX_ERROR("[run] out of memory");
        cx_disc_close(d);
        SafeEnd();
        s_runNote = T_GAME_NO_MEMORY;
        return RG_LIST;
    }
    s_sys.softGpu = s_softGpu;
    {
        extern const u8 *g_cxMemWatch;
        extern u32 g_cxMemWatchAddr;
        char mw[32];
        g_cxMemWatch = NULL;
        IniString("game:\\harissacube.ini", "memwatch", mw, sizeof(mw));
        if (mw[0])
        {
            u32 a = (u32)strtoul(mw, NULL, 16), phys = a & 0x1FFFFFFCu;
            if (phys + 4 <= g_cxRamAlloc)
            {
                g_cxMemWatchAddr = a;
                g_cxMemWatch = s_sys.bus.ram + phys;
                CX_INFO("[test] memwatch %08X", a);
            }
        }
    }
    fonts = cx_system_load_fonts(&s_sys, "game:\\data\\sys");
    if (useJit && cx_jit_init(&s_sys, s_jitMem, JIT_BYTES, FlushIcache))
    {
        CX_WARN("[run] recompiler unavailable, interpreter used");
        useJit = 0;
    }
    if (useJit) s_sys.jit->checkStores = s_codeCheck >= 0 ? s_codeCheck : gameId ? cx_game_profile(gameId)->codeCheck : 0;
    if (useJit && s_sys.jit->checkStores == 2)
    {
        u32 sites[CX_JIT_CKSITES + 1], k = 0;
        char t[400];
        const char *q = t;
        t[0] = 0;
        IniString("game:\\harissacube.ini", "codesites", t, sizeof(t));
        while (*q && k < CX_JIT_CKSITES)
        {
            sites[k++] = (u32)strtoul(q, NULL, 16);
            q = strchr(q, ',');
            if (!q) break;
            q++;
        }
        sites[k] = 0;
        cx_jit_ck_sites(s_sys.jit, k ? sites : gameId ? cx_game_profile(gameId)->codeSites : NULL);
        if (!s_sys.jit->ckSiteN) s_sys.jit->checkStores = 1;
        CX_INFO("[jit] stores checked for code: %s (%u sites)", s_sys.jit->checkStores == 2 ? "the code-writing sites only" : "all",
                s_sys.jit->ckSiteN);
    }
    if (useJit && g_cxWindow && s_sys.bus.ram == g_cxWindow)
    {
        s_sys.jit->fastMem = 1;
        CX_INFO("[jit] fastmem: RAM in the window at %08X (%u KB pages, %u MB reserved)", (u32)(uintptr_t)g_cxWindow,
                g_cxWindowPageKb, g_cxWindowSize >> 20);
    }
    s_fmLearnFile = IniInt("game:\\harissacube.ini", "fmlearn", 1);
    if (useJit && s_fmLearnFile) FmLearnLoad(s_sys.jit, gameId);
    if (useJit && IniInt("game:\\harissacube.ini", "jitframecheck", 0))
    {
        s_sys.jit->frameCheck = 1;
        cx_jit_reset(s_sys.jit);
    }
    if (useJit && IniInt("game:\\harissacube.ini", "jitdown", 1))
    {
        s_sys.jit->downCount = 1;
        cx_jit_reset(s_sys.jit);
    }
    if (useJit) s_sys.jit->niFlush = s_niFlush;
    if (useJit) s_sys.jit->noHpStores = !s_hpStores;
    if (useJit) s_sys.jit->noFollow = !IniInt("game:\\harissacube.ini", "jitfollow", 1);
    if (useJit) s_sys.jit->fastMul = IniInt("game:\\harissacube.ini", "fastmul", 0);
    if (useJit) s_sys.jit->fcLru = IniInt("game:\\harissacube.ini", "fclru", 0);
    if (useJit) s_sys.jit->followTaken = IniInt("game:\\harissacube.ini", "jitfwdtaken", 0);
    if (useJit && !IniInt("game:\\harissacube.ini", "jithcr", 1))
    {
        s_sys.jit->hostCr0 = 0;
        cx_jit_reset(s_sys.jit);
    }
    if (useJit) s_sys.jit->tailExits = IniInt("game:\\harissacube.ini", "jittail", 0);
    if (useJit) s_sys.jit->fcmpC = IniInt("game:\\harissacube.ini", "jitfcmpc", 1);
    if (useJit) s_sys.jit->idleChain = IniInt("game:\\harissacube.ini", "jitidlechain", 0);
    if (useJit) s_sys.jit->idleCalls = IniInt("game:\\harissacube.ini", "jitidlecall", 1);
    if (useJit) s_sys.jit->exactRet = IniInt("game:\\harissacube.ini", "jitexactret", 1);
    if (useJit) s_sys.jit->staticRegs = IniInt("game:\\harissacube.ini", "jitstatic", 0);
    if (useJit) s_sys.jit->maxInsns = (u32)IniInt("game:\\harissacube.ini", "jitmaxinsns", 0);
    if (useJit) s_sys.jit->shortStores = IniInt("game:\\harissacube.ini", "jitshortst", 1);
    if (useJit) s_sys.jit->fpCtx = IniInt("game:\\harissacube.ini", "jitfpctx", 0);
    if (useJit) s_sys.jit->deadWb = IniInt("game:\\harissacube.ini", "jitdeadwb", 1);
    if (useJit) s_sys.jit->fifoKeepSlow = IniInt("game:\\harissacube.ini", "jitfifoslow", 1);
    if (useJit) s_sys.jit->pureC = IniInt("game:\\harissacube.ini", "jitpurec", 0);
    if (useJit) s_sys.jit->hintSlow = IniInt("game:\\harissacube.ini", "jithint", 1);
    if (useJit) s_sys.jit->noStopAtBlock = IniInt("game:\\harissacube.ini", "jitnostop", 0);
    if (useJit) s_sys.jit->adaptSplit = IniInt("game:\\harissacube.ini", "jitsplit", 1);
    if (useJit) s_sys.jit->coldCapKb = (u32)IniInt("game:\\harissacube.ini", "jitcoldkb", 0);
    if (useJit) s_sys.jit->joins = IniInt("game:\\harissacube.ini", "jitjoin", 1);
    if (useJit) s_sys.jit->joinKnow = IniInt("game:\\harissacube.ini", "jitjoinknow", 1);
    if (useJit) s_sys.jit->joinResume = IniInt("game:\\harissacube.ini", "jitjoin2", 0);
    if (useJit) s_sys.jit->fpscrNative = IniInt("game:\\harissacube.ini", "jitfpscr", 1);
    if (useJit) s_sys.jit->leafMax = (u32)IniInt("game:\\harissacube.ini", "jitleaf", 32);
    if (useJit) s_sys.jit->fwdSkip = IniInt("game:\\harissacube.ini", "jitfwdskip", 0);
    if (useJit) s_sys.jit->entryCheck = IniInt("game:\\harissacube.ini", "jitentry", 1);
    if (useJit) s_sys.jit->linkSuffix = IniInt("game:\\harissacube.ini", "jitsuffix", 1);
    if (useJit && IniInt("game:\\harissacube.ini", "jitlate", 1))
    {
        s_sys.jit->lateEvents = 1;
        cx_jit_reset(s_sys.jit);
    }
    g_cxThpOn = IniInt("game:\\harissacube.ini", "thphle", 1);
    s_thpThread = IniInt("game:\\harissacube.ini", "thpthread", 5);
    s_thpThread2 = IniInt("game:\\harissacube.ini", "thpthread2", 0);
    g_cxThpStaged = IniInt("game:\\harissacube.ini", "thpstaged", 1);
    g_cxThpSplitNoSync = !IniInt("game:\\harissacube.ini", "thpsplitsync", 0);
    g_cxRecomp = IniInt("game:\\harissacube.ini", "recomp", 0);
    g_cxRcTrace = IniInt("game:\\harissacube.ini", "rctrace", 0);
    g_cxRcTime = IniInt("game:\\harissacube.ini", "rctime", 0);
    if (useJit && !g_cxWii && IniInt("game:\\harissacube.ini", "jitcards", 0))
    {
        s_sys.bus.cardsOn = 1;
        memset(s_sys.bus.ram + CX_CARD_OFF, 0xFF, CX_CARD_PAGES * 2);
        s_sys.jit->cardOn = 1;
    }
    if (useJit) s_sys.jit->hle = IniInt("game:\\harissacube.ini", "hle", 1);
    if (useJit) s_sys.jit->hleMask = (u32)IniInt("game:\\harissacube.ini", "hlemask", 0x7FF6FF);
    if (useJit) s_sys.jit->rcBelady = IniInt("game:\\harissacube.ini", "jitbelady", 1);
    if (useJit) s_sys.jit->codePrefetch = (u32)IniInt("game:\\harissacube.ini", "jitcodepf", 0);
    if (useJit) s_sys.jit->dataPrefetch = (u32)IniInt("game:\\harissacube.ini", "jitdatapf", 0);
    if (useJit) s_sys.jit->storeFwd = IniInt("game:\\harissacube.ini", "jitfwd", 0);
    if (useJit) s_sys.jit->fifoKeep = IniInt("game:\\harissacube.ini", "jitfifokeep", 1);
    if (useJit) s_sys.jit->retStack = IniInt("game:\\harissacube.ini", "jitret", 0);
    if (useJit) s_sys.jit->rfiNative = IniInt("game:\\harissacube.ini", "jitrfi", 0);
    if (useJit) s_sys.jit->pollSkip = IniInt("game:\\harissacube.ini", "pollskip", 7);
    s_autoFix = IniInt("game:\\harissacube.ini", "autofix", 1);
    if (useJit) s_sys.jit->pollCharge = IniInt("game:\\harissacube.ini", "pollcharge", s_autoFix ? 2048 : 0);
    if (useJit)
    {
        int ya = IniInt("game:\\harissacube.ini", "yieldauto", s_autoFix);
        s_sys.jit->yieldAuto = ya == 2 || (ya && g_cxYieldIdleForce < 0);
        s_sys.jit->yieldGap = IniInt("game:\\harissacube.ini", "yieldgap", 2000);
    }
    if (useJit) s_sys.jit->strNative = IniInt("game:\\harissacube.ini", "jitstr", 1);
    if (useJit) s_sys.jit->brxNative = IniInt("game:\\harissacube.ini", "jitbrx", 1);
    if (useJit) s_sys.jit->dmalNative = IniInt("game:\\harissacube.ini", "jitdmal", 1);
    if (useJit) s_sys.jit->qScale = IniInt("game:\\harissacube.ini", "jitqscale", 1);
    {
        extern u32 g_cxSkipFn[4], g_cxSkipEvery;
        char t[64];
        const char *q = t;
        u32 k = 0;
        t[0] = 0;
        IniString("game:\\harissacube.ini", "jitskipfn", t, sizeof(t));
        while (*q && k < 4)
        {
            g_cxSkipFn[k++] = (u32)strtoul(q, NULL, 16);
            q = strchr(q, ',');
            if (!q) break;
            q++;
        }
        g_cxSkipEvery = (u32)IniInt("game:\\harissacube.ini", "jitskipevery", 1);
        {
            extern void cx_jit_phasemark_set(const char *list);
            char pm[640];
            IniString("game:\\harissacube.ini", "phasemark", pm, sizeof(pm));
            cx_jit_phasemark_set(pm);
        }
        t[0] = 0;
        IniString("game:\\harissacube.ini", "jobtrace", t, sizeof(t));
        if (t[0] && !g_cxJobTrace) cx_jobtrace_init(t, "game:\\cache\\jobtrace.txt");
        if (IniInt("game:\\harissacube.ini", "spanprof", 0) > 0)
            cx_spanprof_init("game:\\cache\\spanprof.txt", (u64)IniInt("game:\\harissacube.ini", "spanfrom", 4),
                             (u64)IniInt("game:\\harissacube.ini", "spanprof", 0));
    }
    {
        extern u32 g_cxMutexExtra;
        g_cxMutexExtra = (u32)IniInt("game:\\harissacube.ini", "mxcycles", 0);
    }
    if (useJit) s_sys.jit->hleRet = IniInt("game:\\harissacube.ini", "jithleret", 1);
    if (useJit) s_sys.jit->fifoSpec = IniInt("game:\\harissacube.ini", "jitfifospec", 1);
    if (useJit) s_sys.jit->bclrCont = IniInt("game:\\harissacube.ini", "jitbclr", 0);
    if (useJit) s_sys.jit->leafJoins = IniInt("game:\\harissacube.ini", "jitleafjoin", 1);
    if (useJit && !IniInt("game:\\harissacube.ini", "jitvmtab", 1)) s_sys.jit->vmTab = NULL;
    g_cxVmReadOnly = IniInt("game:\\harissacube.ini", "jitvmro", 1) ? 2u : 0u;
    if (useJit) s_sys.jit->vmClassOn = IniInt("game:\\harissacube.ini", "jitvmclass", 1);
    if (useJit) s_sys.jit->vmNoChain = IniInt("game:\\harissacube.ini", "jitvmnochain", 0);
    if (useJit) s_sys.jit->vmKeepHp = IniInt("game:\\harissacube.ini", "jitvmkeephp", 0);
    if (useJit) s_sys.jit->vmIdleOld = IniInt("game:\\harissacube.ini", "jitvmidleold", 0);
    if (useJit) s_sys.jit->vmInline = IniInt("game:\\harissacube.ini", "jitvminline", s_vmFmLevel >= 3 ? 3 : 0);
    if (useJit) s_sys.jit->ioLog = IniInt("game:\\harissacube.ini", "iolog", 0);
    if (useJit && IniInt("game:\\harissacube.ini", "codediag", 0))
        cx_jit_code_diag(s_sys.jit, IniInt("game:\\harissacube.ini", "codelog", 0));
    if (useJit) s_sys.jit->estNative = IniInt("game:\\harissacube.ini", "jitestnative", 1);
    if (useJit) s_sys.jit->estMemory = IniInt("game:\\harissacube.ini", "jitestmem", 0);
    if (useJit) s_sys.jit->fpccAlways = IniInt("game:\\harissacube.ini", "jitfpcc", 0);
    if (useJit) s_sys.jit->loopCopy = IniInt("game:\\harissacube.ini", "jitloop", 0);
    if (useJit) s_sys.jit->cacheLoops = IniInt("game:\\harissacube.ini", "jitcacheloop", 1);
    if (useJit)
    {
        s_sys.jit->revive = IniInt("game:\\harissacube.ini", "jitrevive", 1) && !s_sys.jit->retStack;
        cx_jit_revive_setup(s_sys.jit);
    }
    if (useJit)
    {
        int poly = IniInt("game:\\harissacube.ini", "jitpoly", -1);
        s_sys.jit->polyIC = poly >= 0 ? poly : gameId ? cx_game_profile(gameId)->polyIC : 0;
    }
    if (useJit) s_sys.jit->followJumps = IniInt("game:\\harissacube.ini", "jitjumps", 1);
    if (useJit) s_sys.jit->dense = (u32)IniInt("game:\\harissacube.ini", "jitdense", (int)s_sys.jit->dense);
    if (useJit) s_sys.jit->linkProf = IniInt("game:\\harissacube.ini", "jitlinkprof", 0);
    if (useJit && IniInt("game:\\harissacube.ini", "jitinsncount", 0))
    {
        s_sys.jit->insnCountCap = 4u << 20;
        s_sys.jit->insnCount = (u64 *)calloc(s_sys.jit->insnCountCap, sizeof(u64));
        if (!s_sys.jit->insnCount) s_sys.jit->insnCountCap = 0;
    }
    if (useJit && IniInt("game:\\harissacube.ini", "jitdump", 0)) { char jp[64]; CachePath(jp, sizeof(jp), "jitdump.txt"); s_sys.jit->dumpFile = fopen(jp, "w"); }
    if (useJit && IniInt("game:\\harissacube.ini", "jitedges", 0))
    {
        s_sys.jit->noChain = 1;
        s_sys.jit->edgeTab = (u32 *)calloc((size_t)CX_JIT_EDGE_SIZE * 4, sizeof(u32));
    }
    if (useJit && IniInt("game:\\harissacube.ini", "jitdiag", 0))
    {
        s_sys.jit->diag = 1;
        s_sys.jit->diagSlot = (u32 *)calloc(3 * CX_JIT_HASH_SIZE, sizeof(u32));
    }
    if (useJit)
        cx_jit_set_pins_lr(s_sys.jit, (u32)IniInt("game:\\harissacube.ini", "jitpin", 6), IniInt("game:\\harissacube.ini", "jitpinlr", 1));
    if (useJit) cx_jit_set_fpins(s_sys.jit, (u32)IniInt("game:\\harissacube.ini", "jitfpin", 0));
    if (useJit) s_sys.jit->padNops =(u32)IniInt("game:\\harissacube.ini", "jitpad", 0);
    if (useJit) s_sys.jit->padFp = IniInt("game:\\harissacube.ini", "jitpadfp", 0);
    if (useJit) s_sys.jit->gapWords = (u32)IniInt("game:\\harissacube.ini", "jitgap", 0);
    if (useJit) s_sys.jit->gatherLimit = s_gatherLimit < 32 ? 32 : s_gatherLimit > CX_JIT_GATHER_MAX ? CX_JIT_GATHER_MAX : s_gatherLimit;
    if (useJit) s_sys.jit->r1h = IniInt("game:\\harissacube.ini", "jitr1h", 1);
    if (useJit) s_sys.jit->gatherWin = IniInt("game:\\harissacube.ini", "gatherwin", 0);
    if (useJit)
        CX_INFO("[jit] code memory %08X-%08X", (u32)(uintptr_t)s_jitMem, (u32)(uintptr_t)s_jitMem + JIT_BYTES);
    if (cx_system_boot_disc(&s_sys, d))
    {
        CX_ERROR("[run] HLE boot failed");
        cx_jit_free(&s_sys);
        cx_system_free(&s_sys);
        SafeEnd();
        s_runNote = T_GAME_BOOT_FAILED;
        return RG_LIST;
    }
    if (s_discCount > 1 && !g_cxWii)
    {
        const char *paths[CX_DISC_MAX];
        int k, at = 0;
        for (k = 0; k < s_discCount; k++)
        {
            paths[k] = s_discPaths[k];
            if (!_stricmp(s_discPaths[k], path)) at = k;
        }
        g_cxDiscAuto = IniInt("game:\\harissacube.ini", "discauto", 1);
        cx_di_set_discs(&s_sys, paths, s_discCount, at, d);
    }
    s_sys.cpu.fastFpu = 1;
    if (!IniInt("game:\\harissacube.ini", "psqftz", 0)) s_sys.cpu.fastFpu = 2;
    if (IniInt("game:\\harissacube.ini", "exactfpu", 0)) s_sys.cpu.fastFpu = 0;
    g_cxFastKeepFlags = IniInt("game:\\harissacube.ini", "fastflags", 0);
    s_sys.audioSink = xb_audio_sink;
    s_sys.audioUser = NULL;
    {
        char card[128];
        IniString("game:\\harissacube.ini", "cardfile", card, sizeof(card));
        cx_memcard_insert(&s_sys, 0, card[0] ? card : "game:\\MemoryCardA.raw");
    }
    s_uiDev = dev;
    s_badge[0] = 0;
    if (!s_softGpu && s_hwGpu) gx = xb_gx_create(&s_sys, dev);
    g_gxCpuFrames = &s_sys.frames;
    if (gx)
    {
        char path[64], name[32];
        _snprintf(name, sizeof(name), "shaders_%.6s.bin", s_sys.gameId);
        name[sizeof(name) - 1] = 0;
        CachePath(path, sizeof(path), name);
        xb_gx_shader_cache(gx, path);
    }
    if (s_sys.jit && IniInt("game:\\harissacube.ini", "jittrace", 0))
    {
        char path[64], name[32];
        FILE *f;
        _snprintf(name, sizeof(name), "edges_%.6s.bin", s_sys.gameId);
        name[sizeof(name) - 1] = 0;
        CachePath(path, sizeof(path), name);
        f = fopen(path, "rb");
        if (f)
        {
            long size;
            void *data;
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = malloc((size_t)size + 1);
            if (data && fread(data, 1, (size_t)size, f) == (size_t)size && !cx_jit_prof_load(s_sys.jit, data, (u32)(size / 16)))
            {
                s_sys.jit->tracePct = (u32)IniInt("game:\\harissacube.ini", "tracepct", 90);
                s_sys.jit->traceMin = (u32)IniInt("game:\\harissacube.ini", "tracemin", 200);
                s_sys.jit->traceFollow = IniInt("game:\\harissacube.ini", "tracefollow", 1);
                s_sys.jit->coldTailPct = (u32)IniInt("game:\\harissacube.ini", "coldtail", 0);
                cx_jit_reset(s_sys.jit);
                CX_INFO("[jit] hot paths from %s (%ld edges, %u%%, min %u)", path, size / 16, s_sys.jit->tracePct,
                        s_sys.jit->traceMin);
            }
            free(data);
            fclose(f);
        }
        else CX_WARN("[jit] no edge profile %s", path);
    }
    if (s_sys.jit && IniInt("game:\\harissacube.ini", "jitbchint", 0))
    {
        char path[64], name[32];
        FILE *f;
        _snprintf(name, sizeof(name), "bchint_%.6s.bin", s_sys.gameId);
        name[sizeof(name) - 1] = 0;
        CachePath(path, sizeof(path), name);
        f = fopen(path, "rb");
        if (f)
        {
            long size;
            u32 *data;
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = (u32 *)malloc((size_t)size + 8);
            if (data && fread(data, 1, (size_t)size, f) == (size_t)size)
            {
                s_sys.jit->bcHint = data;
                s_sys.jit->bcHintCount = (u32)(size / 8);
                cx_jit_reset(s_sys.jit);
                CX_INFO("[jit] branch hints from %s (%ld branches)", path, size / 8);
            }
            else free(data);
            fclose(f);
        }
        else CX_WARN("[jit] no branch hints %s", path);
    }
    if (s_loadState)
    {
        char path[96];
        TestStatePath(path, sizeof(path));
        if (StateLoad(path)) CX_WARN("[state] cannot load %s", path);
        else
        {
            u32 a = (s_sys.cpu.pc & g_cxRamMask & ~3u) - 16, k;
            CX_INFO("[state] loaded %s (frame %llu), pc %08X", path, (unsigned long long)s_sys.frames, s_sys.cpu.pc);
            cx_jobtrace_clear();
            for (k = 0; k < 8; k++) CX_INFO("[state]   %08X: %08X", 0x80000000u | (a + 4 * k), cx_load_be32(s_sys.bus.ram + a + 4 * k));
        }
    }
    memset(&prev, 0, sizeof(prev));
    if (s_sys.jit)
    {
        s_sys.jit->clock = MftbClock;
        s_sys.gpu.clock = MftbClock;
        { extern u64 (*g_cxEventClock)(void); g_cxEventClock = MftbClock; }
        if (jitProf) s_sys.jit->helperHist = (u32 *)calloc(65536, sizeof(u32));
        if (jitProf == 3)
        {
            s_sys.jit->profLast = MftbClock();
            s_sys.jit->profPrev = &s_sys.jit->profC;
            s_sys.jit->profBlocks = 1;
            s_sys.jit->profPc = s_jitProfPc;
            cx_jit_reset(s_sys.jit);
        }
        if (jitProf == 4)
        {
            s_sys.jit->profStamp = 1;
            cx_jit_reset(s_sys.jit);
            s_samplerQuit = 0;
            sampler = CreateThread(NULL, 16 * 1024, StampSampler, NULL, CREATE_SUSPENDED, NULL);
            if (sampler)
            {
                XSetThreadProcessor(sampler, (DWORD)IniInt("game:\\harissacube.ini", "samplerthread", 4));
                if (IniInt("game:\\harissacube.ini", "samplerprio", 0)) SetThreadPriority(sampler, THREAD_PRIORITY_ABOVE_NORMAL);
                ResumeThread(sampler);
            }
        }
        if (jitProf == 2)
        {
            s_samplerQuit = 0;
            sampler = CreateThread(NULL, 16 * 1024, SamplerThread, NULL, CREATE_SUSPENDED, NULL);
            if (sampler)
            {
                XSetThreadProcessor(sampler, 4);
                ResumeThread(sampler);
            }
        }
    }
    MemLog("booted");
    CX_INFO("[run] %s booted (%s, %d fonts)", s_sys.gameId, useJit ? "recompiler" : "interpreter", fonts);
    cx_gx_vtxjit_init(s_vtxJit ? s_vtxMem : NULL, VTXJIT_BYTES, FlushIcache, 0);
    if (gx && s_gpuThread) split = !RtStart(dev, gx);
    if (split) PtStart();
    s_c2.enabled = IniInt("game:\\harissacube.ini", "core2", 0);
    s_c2.hw = IniInt("game:\\harissacube.ini", "core2thread", 3);
    s_c2.want = s_c2.enabled;
    {
        CxSplitConfig sc;
        s_sp.enabled = IniInt("game:\\harissacube.ini", "split", 1) && !s_c2.enabled && !g_cxWii && useJit &&
                       cx_split_config_for(s_sys.gameId, &sc);
    }
    s_sp.hw = IniInt("game:\\harissacube.ini", "splitthread", 4);
    L2Start();
    {
        int keep = s_dspThread;
        int beside = IniInt("game:\\harissacube.ini", "dspbeside", -1);
        if (beside < 0) beside = gameId ? cx_game_profile(gameId)->dspBeside : 0;
        {
            extern int g_cxDlCheck;
            int dc = IniInt("game:\\harissacube.ini", "rtdlcheck", -1);
            g_cxDlCheck = dc >= 0 ? dc : gameId && cx_game_profile(gameId)->dlCheck ? cx_game_profile(gameId)->dlCheck : 8;
        }
        g_cxGxDecMerge = IniInt("game:\\harissacube.ini", "decmerge", -1);
        if (g_cxGxDecMerge < 0) g_cxGxDecMerge = gameId ? cx_game_profile(gameId)->decMerge : 0;
        {
            int cl = IniInt("game:\\harissacube.ini", "copylive", -1);
            g_gxCopyLive = cl >= 0 ? (u32)cl : gameId ? cx_game_profile(gameId)->copyRam : 0;
        }
        g_cxRtSkipNow = 0;
        s_rtSkipOk = !g_gxCopyLive && s_ramXfb != 1 && !s_sp.enabled;
        if (s_rtSkipIni != RTSKIP_UNSET) cfg.rtSkip = s_rtSkipIni;
        RtSkipSet(cfg.rtSkip, 1);
        if (g_cxDrawFn || g_cxDrawFnPc) CX_INFO("[gx] game frame skip: %d", s_frameSkip);
        else if (s_rtSkip && !s_rtSkipOk) CX_INFO("[gx] render frame skip off for this game (copies to RAM, picture from RAM or split mode)");
        else if (s_rtSkip) CX_INFO("[gx] render frame skip: %d (%s)", s_rtSkip, s_rtSkipIni != RTSKIP_UNSET ? "harissacube.ini" : "settings");
        if (s_q2.thread && s_render2 == 1 && s_dspThread == s_render2Thread) beside = 1;
        if (s_sp.enabled && s_dspThread == s_sp.hw) s_dspThread = IniInt("game:\\harissacube.ini", "splitdspthread", 1);
        else if (!s_sp.enabled && beside && (s_dspThread == 4 || s_dspThread == s_render2Thread)) s_dspThread = 1;
        s_spinTicks = (u32)IniInt("game:\\harissacube.ini", "spinus", (s_sp.enabled || beside) ? 0 : 200) * 50;
        s_dspYieldSmt = IniInt("game:\\harissacube.ini", "dspyieldsmt", 1);
        DtStart();
        Render2Reset();
        s_dspThread = keep;
    }
    s_sp.verify = IniInt("game:\\harissacube.ini", "splitverify", 0);
    s_sp.step = IniInt("game:\\harissacube.ini", "splitstep", 0);
    s_sp.pump = IniInt("game:\\harissacube.ini", "splitpump", 100000);
    s_sp.log = IniInt("game:\\harissacube.ini", "splitlog", 0);
    {
        extern int g_cxSplitTrace;
        extern u32 g_cxSplitTraceFrom;
        g_cxSplitTrace = IniInt("game:\\harissacube.ini", "splittrace", 0);
        g_cxSplitTraceFrom = (u32)IniInt("game:\\harissacube.ini", "splittracefrom", 0);
    }
    s_sp.hleB = IniInt("game:\\harissacube.ini", "splithle", 0);
    s_sp.jitB = IniInt("game:\\harissacube.ini", "splitjit", 1);
    s_sp.want = s_sp.enabled;
    TtStart();
    lastXfb = cx_gpu_xfb_copies(&s_sys);
    UiInputInit(&in);
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    lastCycles = s_sys.cpu.cycles;
    lastFrames = s_sys.frames;
    tb0 = MftbClock();
    tDraw = t0;
    for (;;)
    {
        double secs, drawAge;
        do
        {
            LARGE_INTEGER s0;
            if (s_cpuTrace && !s_traced && s_sys.frames >= (u64)s_cpuTrace)
            {
                s_traced = 1;
                if (CpuTraceResolve())
                {
                    BOOL ok = s_traceStart(CacheFile("harissacube.pix2"));
                    RunSlice(&s_sys, (u64)s_cpuTraceCycles);
                    s_traceStop();
                    CX_INFO("[trace] %s: %d Gekko cycles from frame %llu to cache\\harissacube.pix2",
                            ok ? "recorded" : "failed", s_cpuTraceCycles, (unsigned long long)s_sys.frames);
                }
            }
            QueryPerformanceCounter(&s0);
            if (s_saveStateAt && s_sys.frames >= (u64)s_saveStateAt && SplitReadyToSave())
            {
                char path[96];
                TestStatePath(path, sizeof(path));
                if (s_saveFile[0])
                {
                    char name[64];
                    _snprintf(name, sizeof(name), "%s.cxs", s_saveFile);
                    name[sizeof(name) - 1] = 0;
                    DrivePath("states", path, sizeof(path), name);
                }
                StateCopiesToRam(gx);
                Core2Stop(1);
                CX_INFO("[state] %s %s at frame %llu", StateSave(path) ? "cannot write" : "written to", path,
                        (unsigned long long)s_sys.frames);
                s_saveStateAt = 0;
            }
            XINPUT_STATE frontSt;
            memset(&frontSt, 0, sizeof(frontSt));
            {
                XINPUT_STATE st[4];
                int on[4], u, front = -1;
                for (u = 0; u < 4; u++)
                {
                    on[u] = XInputGetState(u, &st[u]) == ERROR_SUCCESS;
                    if (on[u] && front < 0) front = u;
                }
                if (front >= 0) frontSt = st[front];
                {
                    const u32 *code = cfg.fps30 ? fps30Codes : NULL;
                    int mw;
                    if (code)
                        for (; code[0]; code += 2) ArWrite(code[0], code[1]);
                    for (mw = 0; mw < s_memWriteN; mw++) ArWrite(s_memWrite[mw][0], s_memWrite[mw][1]);
                }
                if (s_hasPadScript && s_extSwapN)
                {
                    int e;
                    for (e = 0; e < s_extSwapN; e++)
                        if (s_sys.frames == s_extSwap[e][0]) g_cxWiiExt[0] = (int)s_extSwap[e][1];
                }
                for (u = 0; u < 4; u++) g_cxWiiPtrAbs[u] = s_wiiMaps[u].ptrAbs;
                for (u = 0; u < 4; u++)
                    g_cxWiiTiltPad[u] = s_wiiTiltIni || s_wiiMaps[u].tilt == CX_STICK_LEFT || s_wiiMaps[u].tilt == CX_STICK_RIGHT;
                if (s_hasPadScript) cx_padscript_apply(&s_padScript, s_sys.frames, &s_sys.pads[0]);
                else
                    for (u = 0; u < 4; u++)
                    {
                        CxPadState *p = &s_sys.pads[u];
                        if (s_padHeldMask[u])
                        {
                            s_padHeldMask[u] &= on[u] ? st[u].Gamepad.wButtons : 0;
                            st[u].Gamepad.wButtons &= ~s_padHeldMask[u];
                        }
                        if (on[u]) PadFromXInput(u, front, &st[u], p);
                        else
                        {
                            memset(p, 0, sizeof(*p));
                            p->stickX = p->stickY = p->cX = p->cY = 128;
                        }
                        p->connected = u == 0 ? 1 : on[u];
                    }
            }
            {
                WORD b = frontSt.Gamepad.wButtons;
                DWORD now = GetTickCount();
                if (b & XINPUT_GAMEPAD_BACK)
                {
                    WORD down = b & ~prevButtons;
                    if (!backSince)
                    {
                        backSince = now | 1;
                        backUsed = backHinted = 0;
                        backHeld = 0;
                    }
                    else
                        backHeld += now - backPolled > 100 ? 100 : now - backPolled;
                    backPolled = now;
                    if (down & XINPUT_GAMEPAD_RIGHT_SHOULDER) { action = ACT_SAVE; backUsed = 1; }
                    if (down & XINPUT_GAMEPAD_LEFT_SHOULDER) { action = ACT_LOAD; backUsed = 1; }
                    if (down & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
                    {
                        s_stateSlot += (down & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : -1;
                        if (s_stateSlot < 1) s_stateSlot = 9;
                        if (s_stateSlot > 9) s_stateSlot = 1;
                        Osd(StateExists(s_stateSlot) ? T_SLOT_SAVED : T_SLOT_EMPTY, s_stateSlot);
                        backUsed = 1;
                    }
                    if (!backUsed && backHeld >= 1000 && !backHinted)
                    {
                        Osd(T_KEEP_HOLDING_GAMES, 0);
                        backHinted = 1;
                    }
                    if (!backUsed && backHeld >= 3000)
                    {
                        CX_INFO("[pad] BACK held 3 s: back to the games list");
                        leave = 1;
                    }
                }
                else
                {
                    if (backSince && !backUsed && backHeld < 600) menuRequest = 1;
                    backSince = 0;
                }
                prevButtons = b;
            }
            if (s_menuAt && s_sys.frames >= s_menuAt)
            {
                s_menuAt = 0;
                menuRequest = 1;
            }
            if (action == ACT_SAVE) saveWait = 1;
            else if (action == ACT_LOAD)
            {
                saveWait = 0;
                LoadStateNow();
                lastCycles = s_sys.cpu.cycles;
                lastFrames = s_sys.frames;
            }
            if (saveWait && (crashed || SplitReadyToSave() || ++saveWait > 600))
            {
                saveWait = 0;
                SaveStateNow();
            }
            action = ACT_NONE;
            RumbleUpdate(crashed);
            if (s_c2.want && !crashed) Core2Start();
            if (s_sp.want && !crashed && !saveWait) SplitStart();
            if (!crashed && RunSlice(&s_sys, (u32)(cx_hz() / 60)))
            {
                crashed = 1;
                CX_ERROR("[run] exception in the emulator at pc %08X (frame %llu)", s_sys.cpu.pc,
                         (unsigned long long)s_sys.frames);
            }
            if (!crashed && g_cxGameDead && s_autoFix)
            {
                crashed = 1;
                s_gameDead = g_cxGameDead;
                CX_ERROR("[run] the game crashed (program exception storm at %08X, frame %llu): stopped", s_gameDead,
                         (unsigned long long)s_sys.frames);
            }
            QueryPerformanceCounter(&t1);
            emuQpc += (u64)(t1.QuadPart - s0.QuadPart);
            s_busyQpc += (u64)(t1.QuadPart - s0.QuadPart);
            if (s_sys.exi.card[0].dirty && s_sys.cpu.cycles - s_sys.exi.card[0].lastChange > cx_hz() / 2)
                cx_memcard_flush(&s_sys, 0);
            int copyPic = gx && !crashed && (split ? cx_gpu_xfb_copies(&s_sys) != lastXfb : xb_gx_new_frame(gx)), ramPic = 0;
            if (copyPic)
            {
                lastCopyFrame = s_sys.frames;
                ramRefSet = 0;
            }
            else if (gx && !crashed && s_ramXfb && s_sys.frames != lastRamFrame &&
                     s_sys.frames - lastCopyFrame >= (u64)(s_ramXfb == 2 ? 20 : 3))
            {
                u32 w, h, lineBytes, top = cx_vi_xfb_top(&s_sys), hash;
                cx_vi_xfb_layout(&s_sys, &w, &h, &lineBytes);
                hash = RamXfbHash(top, w, h, lineBytes);
                lastRamFrame = s_sys.frames;
                if (!ramRefSet)
                {
                    ramRef = hash;
                    ramRefSet = 1;
                }
                else if (hash != ramRef)
                {
                    ramRef = hash;
                    g_xbRamXfbW = w;
                    g_xbRamXfbH = h;
                    g_xbRamXfbLine = lineBytes;
                    ramPic = 1;
                    if (s_ramXfb == 2 && !ramTold)
                    {
                        ramTold = 1;
                        CX_WARN("[doctor] no display copy for %u frames and the CPU writes the XFB: pictures shown from RAM "
                                "(frame %u; ramxfb=0 turns this off)", (u32)(s_sys.frames - lastCopyFrame), (u32)s_sys.frames);
                    }
                }
            }
            if (copyPic || ramPic)
            {
                if (!picCount++) picTick = GetTickCount();
                lastXfb = cx_gpu_xfb_copies(&s_sys);
                if (split && presentsSent - s_rt.presentsDone >= s_inFlight)
                {
                    u64 w0 = __mftb();
                    while (presentsSent - s_rt.presentsDone >= s_inFlight) Sleep(0);
                    s_presentWait += __mftb() - w0;
                }
                if (s_sceneAt && s_sys.frames >= s_sceneAt)
                {
                    char nm[48], path[96];
                    _snprintf(nm, sizeof(nm), "scenes\\%.6s_%u.dff", s_sys.gameId, (u32)s_sys.frames);
                    nm[sizeof(nm) - 1] = 0;
                    CachePath(path, sizeof(path), nm);
                    StateCopiesToRam(gx);
                    if (cx_dff_rec_begin(&s_sys, path, s_sceneFrames ? s_sceneFrames : 1))
                        CX_WARN("[scenedump] cannot start (out of memory?)");
                    s_sceneAt = 0;
                }
                if (s_shotEvery && s_sys.frames >= s_shotAt && s_sys.frames <= s_shotTo)
                {
                    char shot[64];
                    char nm[40];
                    _snprintf(nm, sizeof(nm), "shots\\shot_%05u.bmp", (u32)s_sys.frames);
                    nm[sizeof(nm) - 1] = 0;
                    CachePath(shot, sizeof(shot), nm);
                    xb_gx_request_shot(gx, shot);
                    s_shotAt = (u32)s_sys.frames + s_shotEvery;
                }
                if (s_shotNext < s_shotCount && s_sys.frames >= s_shots[s_shotNext])
                {
                    char shot[64];
                    char nm[40];
                    _snprintf(nm, sizeof(nm), "shots\\shot_%05u.bmp", (u32)s_shots[s_shotNext]);
                    nm[sizeof(nm) - 1] = 0;
                    CachePath(shot, sizeof(shot), nm);
                    xb_gx_request_shot(gx, shot);
                    s_shotNext++;
                }
                {
                    u32 vw, vh;
                    cx_vi_size(&s_sys, &vw, &vh);
                    g_xbViW = vw;
                    g_xbViH = vh;
                    g_cxRtViLines = vh;
                }
                if (split)
                {
                    cx_gpu_ring_special(&s_sys, ramPic ? RT_PRESENT_RAM : RT_PRESENT, cx_vi_xfb_top(&s_sys));
                    presentsSent++;
                }
                else if (ramPic)
                    xb_gx_present_ram(gx, cx_vi_xfb_top(&s_sys), GameOverlay, NULL);
                else
                    xb_gx_present(gx, cx_vi_xfb_top(&s_sys), GameOverlay, NULL);
                pictures++;
                tPresent = t1;
                {
                    LARGE_INTEGER tp;
                    QueryPerformanceCounter(&tp);
                    s_inputToPicture += (u64)(tp.QuadPart - s0.QuadPart);
                    s_inputToPictureN++;
                }
            }
            if (s_speedLimit && !crashed)
            {
                static u64 refCycles, refQpc;
                u64 emuTicks = s_sys.cpu.cycles >= refCycles
                                   ? (u64)((double)(s_sys.cpu.cycles - refCycles) * (double)f.QuadPart / (double)cx_hz())
                                   : 0;
                u64 real = (u64)(t1.QuadPart) - refQpc;
                if (!refQpc || s_sys.cpu.cycles < refCycles || emuTicks > real + (u64)f.QuadPart / 10)
                {
                    refCycles = s_sys.cpu.cycles;
                    refQpc = (u64)t1.QuadPart;
                }
                else if (real > emuTicks + (u64)f.QuadPart / 20)
                {
                    refCycles = s_sys.cpu.cycles;
                    refQpc = (u64)t1.QuadPart - (u64)f.QuadPart / 20;
                }
                else
                {
                    u64 w0 = __mftb();
                    int wq;
                    while ((u64)t1.QuadPart - refQpc + (u64)f.QuadPart / 2000 < emuTicks ||
                           ((wq = xb_audio_queued_ms()) > xb_audio_target_ms() + 50 &&
                            (u64)t1.QuadPart - refQpc < emuTicks + (u64)f.QuadPart / 50))
                    {
                        Sleep(1);
                        QueryPerformanceCounter(&t1);
                    }
                    s_limitWait += __mftb() - w0;
                    real = (u64)(t1.QuadPart) - refQpc;
                    if (real > (u64)f.QuadPart * 10)
                    {
                        u64 late = real > emuTicks ? real - emuTicks : 0;
                        refCycles = s_sys.cpu.cycles;
                        refQpc = (u64)t1.QuadPart - late;
                    }
                }
            }
            drawAge = (double)(t1.QuadPart - tDraw.QuadPart) / (double)f.QuadPart;
        } while (!crashed && drawAge < 0.25 && !menuRequest && !leave);
        tDraw = t1;
        if (cx_fenv_reliable())
        {
            static u32 rnFixes;
            int rn = cx_fenv_get_round();
            if (rn)
            {
                if (++rnFixes <= 5) CX_WARN("[fpu] rounding mode %d found at the front end (set back to nearest)", rn);
                cx_fenv_set_round(0);
            }
        }
        secs = (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        if (secs - lastSecs >= 1.0)
        {
            double dt = secs - lastSecs;
            speed = (double)(s_sys.cpu.cycles - lastCycles) / dt / (double)cx_hz() * 100.0;
            fps = (double)(s_sys.frames - lastFrames) / dt;
            {
                static u32 lastDrop;
                static u64 lastCopies;
                u64 copies = cx_gpu_xfb_copies(&s_sys);
                u32 drop = g_cxXfbDropped, shown = pictures - lastPictures;
                u32 nCopies = copies > lastCopies ? (u32)(copies - lastCopies) : 0, nDrop = drop - lastDrop;
                gamePps = (double)shown / dt;
                gameFps = gamePps * (nCopies ? (double)(nCopies > nDrop ? nCopies - nDrop : 0) / nCopies : 1.0);
                lastDrop = drop;
                lastCopies = copies;
            }
            lastPictures = pictures;
            {
                static u64 lastBusy;
                MEMORYSTATUS ms;
                badgeCpu = (int)((double)(s_busyQpc - lastBusy) / (dt * (double)f.QuadPart) * 100.0 + 0.5);
                lastBusy = s_busyQpc;
                GlobalMemoryStatus(&ms);
                badgeRamMb = (int)((ms.dwTotalPhys - ms.dwAvailPhys) >> 20);
            }
            HeapCheck("CPU thread, once a second", 1);
            if (g_cxSplitOn) cx_split_log();
            {
                static u64 lastWait;
                MEMORYSTATUS msNow;
                GlobalMemoryStatus(&msNow);
                CX_INFO("[perf] %.1f s: frame %llu, %.1f FPS, %.1f%% speed, %.1f VI/s, %.1f MIPS, pc %08X; waited for presents %.1f%%; %u MB free",
                        secs, (unsigned long long)s_sys.frames, gameFps, speed, fps,
                        (double)(s_sys.cpu.cycles - lastCycles) / dt / 1e6, s_sys.cpu.pc,
                        (double)(s_presentWait - lastWait) / (dt * 49.875e6) * 100.0, (unsigned)(msNow.dwAvailPhys >> 20));
                s_dbg.presentWait = (double)(s_presentWait - lastWait) / (dt * 49.875e6) * 100.0;
                lastWait = s_presentWait;
                Render2Auto(secs, dt, speed, s_dbg.presentWait);
                RtSkipAuto(secs, dt, speed, s_dbg.presentWait);
                if (g_cxRtSkip)
                {
                    static u64 lastRtSkipped, lastSt[4];
                    CX_INFO("[perf] render frame skip %d of %d: %llu frames not drawn; display copies %llu (whole pictures %llu, parts %llu), presents %llu",
                            g_cxRtSkip, g_cxRtSkip + 1, (unsigned long long)(g_cxRtSkipped - lastRtSkipped),
                            (unsigned long long)(g_cxRtStat[0] - lastSt[0]), (unsigned long long)(g_cxRtStat[1] - lastSt[1]),
                            (unsigned long long)(g_cxRtStat[2] - lastSt[2]), (unsigned long long)(g_cxRtStat[3] - lastSt[3]));
                    lastRtSkipped = g_cxRtSkipped;
                    memcpy(lastSt, g_cxRtStat, sizeof(lastSt));
                }
                {
                    static CxDiscStat lastDs;
                    static u64 lastHt, lastHb, lastHc;
                    const CxDiscStat *ds = &g_cxDiscStat;
                    if (ds->reads < lastDs.reads || g_cxDiscHostCalls < lastHc)
                    {
                        memset(&lastDs, 0, sizeof(lastDs));
                        lastHt = lastHb = lastHc = 0;
                    }
                    if (ds->reads != lastDs.reads || g_cxDiscHostCalls != lastHc)
                    {
                        double hz = (double)g_cxCpuHz / 1000.0;
                        double hms = (double)(g_cxDiscHostTicks - lastHt) / 50000.0;
                        double hmb = (double)(g_cxDiscHostBytes - lastHb) / 1048576.0;
                        CX_INFO("[perf] disc: %llu reads %.2f MB, in flight %.0f ms emulated (CPU idle then %.0f ms); host %llu reads %.2f MB in %.1f ms (%.1f MB/s); totals %llu reads %.1f MB, in flight %.0f ms, idle %.0f ms, host %.0f ms",
                                (unsigned long long)(ds->reads - lastDs.reads), (double)(ds->bytes - lastDs.bytes) / 1048576.0,
                                (double)(ds->flight - lastDs.flight) / hz, (double)(ds->idle - lastDs.idle) / hz,
                                (unsigned long long)(g_cxDiscHostCalls - lastHc), hmb, hms, hms > 0.0 ? hmb * 1000.0 / hms : 0.0,
                                (unsigned long long)ds->reads, (double)ds->bytes / 1048576.0, (double)ds->flight / hz,
                                (double)ds->idle / hz, (double)g_cxDiscHostTicks / 50000.0);
                    }
                    lastDs = *ds;
                    lastHt = g_cxDiscHostTicks;
                    lastHb = g_cxDiscHostBytes;
                    lastHc = g_cxDiscHostCalls;
                }
                {
                    static u64 lastThp;
                    static u64 lastCalls;
                    if (g_cxThpStats.calls != lastCalls && g_cxThpStats.decoded == lastThp)
                        CX_INFO("[perf] THP calls %llu, all left to the game (%llu in total)",
                                (unsigned long long)(g_cxThpStats.calls - lastCalls), (unsigned long long)g_cxThpStats.fallbacks);
                    lastCalls = g_cxThpStats.calls;
                    if (g_cxThpStats.decoded != lastThp)
                    {
                        static u64 lastTicks, lastPix, lastSync;
                        u64 n = g_cxThpStats.decoded - lastThp;
                        CX_INFO("[perf] THP movie frames decoded natively: %llu (%llu left to the game), %.2f ms and %u pixels a frame, %llu waits for the render thread, %llu copies waited for the decoder, %llu draws kept the frame before",
                                (unsigned long long)n, (unsigned long long)g_cxThpStats.fallbacks,
                                (double)(g_cxThpStats.decodeTicks - lastTicks) / 50000.0 / (double)n, (u32)((g_cxThpStats.decodedPixels - lastPix) / n),
                                (unsigned long long)(g_cxThpStats.syncs - lastSync), (unsigned long long)g_cxThpStats.blocked,
                                (unsigned long long)g_cxThpStats.late);
                        lastTicks = g_cxThpStats.decodeTicks;
                        lastPix = g_cxThpStats.decodedPixels;
                        lastSync = g_cxThpStats.syncs;
                    }
                    lastThp = g_cxThpStats.decoded;
                }
                if ((g_cxDrawSkip || g_cxDrawFn || g_cxDrawFnPc) && s_frameSkip)
                {
                    static int tried, hold;
                    static u64 lastLimit2, lastSkips;
                    double waited = (double)(s_limitWait - lastLimit2) / (dt * 49.875e6) * 100.0;
                    int was = g_cxFrameSkip;
                    lastLimit2 = s_limitWait;
                    if (s_frameSkip > 0) g_cxFrameSkip = s_frameSkip;
                    else if (speed < 97.0)
                    {
                        if (tried) hold = 20;
                        tried = 0;
                        if (g_cxFrameSkip < (g_cxDrawFn && speed < 78.0 ? 1 : 2)) g_cxFrameSkip++;
                    }
                    else
                    {
                        tried = 0;
                        if (hold) hold--;
                        else if (g_cxFrameSkip > 0 && waited > 25.0)
                        {
                            g_cxFrameSkip--;
                            tried = 1;
                        }
                    }
                    if (useJit && (was != g_cxFrameSkip || s_sys.jit->stats.drawSkips != lastSkips))
                        CX_INFO("[perf] game frame skip %d of %d (%llu draw phases skipped so far)", g_cxFrameSkip, g_cxFrameSkip + 1,
                                (unsigned long long)s_sys.jit->stats.drawSkips);
                    if (useJit) lastSkips = s_sys.jit->stats.drawSkips;
                }
                if (s_slowCpu && s_slowCpuPatch && !g_cxPatchSeen)
                {
                    static int told;
                    if (!told && s_sys.frames > 600)
                    {
                        told = 1;
                        CX_INFO("[run] slow CPU mode: off, the game's patch is not in memory (another revision of the disc?)");
                    }
                }
                else if (s_slowCpu && s_slowCpuFit && useJit)
                {
                    static int hold, tried, slow;
                    static u64 lastLimit4, lastIdle;
                    static double since, downPps;
                    double waited = (double)(s_limitWait - lastLimit4) / (dt * 49.875e6);
                    double pres = s_dbg.presentWait / 100.0;
                    u64 idleNow = s_sys.jit->stats.idleCycles + s_sys.jit->stats.pollCycles + s_sys.jit->stats.waitCycles +
                                  s_sys.jit->stats.yieldCycles;
                    double ran, busy = dt * (1.0 - waited - pres);
                    int pct = (int)g_cxClockPct, want = pct;
                    if (s_slowCpuFitNew)
                    {
                        s_slowCpuFitNew = 0;
                        hold = tried = slow = 0;
                        since = downPps = 0;
                        lastIdle = idleNow;
                    }
                    ran = speed / 100.0 * dt * (double)cx_hz() - (double)(idleNow >= lastIdle ? idleNow - lastIdle : 0);
                    lastLimit4 = s_limitWait;
                    lastIdle = idleNow;
                    since += dt;
                    slow = speed < 95.0 && pres <= 0.2 ? slow + 1 : 0;
                    if (ran > 0 && pres <= 0.2 && busy > 0.2 * dt && since >= 2.0)
                    {
                        double cap = ran / busy;
                        double perPic = gamePps >= 2.0 ? ran / (gamePps * dt) : 0;
                        double vps = speed > 1.0 ? fps / (speed / 100.0) : 0;
                        int fit = (int)(cap * 0.97 / (double)g_cxCpuHz * 100.0 + 0.5);
                        if (fit < s_slowCpu) fit = s_slowCpu;
                        if (fit > 100) fit = 100;
                        if (pct == 100)
                        {
                            if (speed < 95.0 && fit < 100)
                            {
                                if (tried) hold = 30;
                                tried = 0;
                                want = fit;
                                downPps = gamePps / (speed / 100.0);
                            }
                            else if (tried && speed >= 99.0) tried = 0;
                        }
                        else if (perPic > 0 && vps > 0 && cap >= perPic * (downPps > vps ? downPps : vps) * 1.05)
                        {
                            if (hold) hold--;
                            else
                            {
                                want = 100;
                                tried = 1;
                            }
                        }
                        else if ((slow >= 2 && fit < pct) || (speed >= 99.0 && fit >= pct + 2)) want = fit;
                        if (want != pct)
                        {
                            cx_system_set_clock(&s_sys, (u32)want);
                            since = 0;
                            CX_INFO("[perf] slow CPU mode: emulated CPU %d%% -> %d%% (speed %.1f%%, %.0f M cycles a second of "
                                    "game code, %.2f M a picture, %.1f pictures a second)", pct, want, speed, cap / 1e6,
                                    perPic / 1e6, gameFps);
                        }
                    }
                }
                else if (s_slowCpu)
                {
                    static int hold, tried;
                    static u64 lastLimit3;
                    static double since;
                    double waited = (double)(s_limitWait - lastLimit3) / (dt * 49.875e6) * 100.0;
                    int pct = (int)g_cxClockPct, want = pct;
                    lastLimit3 = s_limitWait;
                    since += dt;
                    if (speed < 95.0 && pct > s_slowCpu && since >= 2.0)
                    {
                        if (tried) hold = 30;
                        tried = 0;
                        want = pct - 10 < s_slowCpu ? s_slowCpu : pct - 10;
                    }
                    else if (speed >= 99.0 && waited > 20.0 && pct < 100 && since >= 2.0)
                    {
                        if (hold) hold--;
                        else
                        {
                            want = pct + 10 > 100 ? 100 : pct + 10;
                            tried = 1;
                        }
                    }
                    if (want != pct)
                    {
                        cx_system_set_clock(&s_sys, (u32)want);
                        since = 0;
                        CX_INFO("[perf] slow CPU mode: emulated CPU %d%% -> %d%% (speed %.1f%%, limiter waited %.1f%%)", pct, want,
                                speed, waited);
                    }
                }
                {
                    static u64 lastLimit;
                    s_dbg.limitWait = (double)(s_limitWait - lastLimit) / (dt * 49.875e6) * 100.0;
                    if (s_limitWait != lastLimit)
                        CX_INFO("[perf] speed limiter waited %.1f%%", (double)(s_limitWait - lastLimit) / (dt * 49.875e6) * 100.0);
                    lastLimit = s_limitWait;
                }
                if (s_inputToPictureN)
                {
                    CX_INFO("[perf] pictures sent %.1f ms after the controllers were read (average of %u)",
                            (double)s_inputToPicture * 1000.0 / (double)f.QuadPart / (double)s_inputToPictureN, (u32)s_inputToPictureN);
                    s_inputToPicture = 0;
                    s_inputToPictureN = 0;
                }
            }
            if (s_sys.jit)
            {
                static int s_flushAt = -1;
                static int s_verify = -1;
                if (s_verify < 0) s_verify = IniInt("game:\\harissacube.ini", "jitverify", 0);
                if (s_verify)
                {
                    u32 bad = cx_jit_verify(s_sys.jit);
                    if (bad) CX_WARN("[jit] %u stale blocks at %.1f s", bad, secs);
                }
                const CxJitStats *st = &s_sys.jit->stats;
                if (s_flushAt < 0) s_flushAt = IniInt("game:\\harissacube.ini", "jitflushat", 0);
                {
                    static int s_replayAt = -1;
                    static double s_replayFrom;
                    CxJit *jj = s_sys.jit;
                    if (s_replayAt < 0) s_replayAt = IniInt("game:\\harissacube.ini", "jitreplay", 0);
                    if (s_replayAt > 0 && !jj->replay && secs >= (double)s_replayAt)
                    {
                        cx_jit_replay_begin(jj);
                        s_replayFrom = secs;
                        s_replayAt = 0;
                        CX_INFO("[replay] begin: way in and out of generated code %.1f ticks", (double)jj->replayCal / 1000.0);
                    }
                    else if (jj->replay && secs >= s_replayFrom + 6.0)
                    {
                        double cal = (double)jj->replayCal / 1000.0, cyc = 3200.0 / 50.0;
                        u64 run3 = jj->replayEntries - jj->replaySkipped;
                        cx_jit_replay_end(jj);
                        CX_INFO("[replay] %llu block runs (%llu not replayed: hardware/interpreter), %llu guest insns (%llu replayed)",
                                (unsigned long long)jj->replayEntries, (unsigned long long)jj->replaySkipped,
                                (unsigned long long)jj->replayInsns, (unsigned long long)jj->replayInsns3);
                        CX_INFO("[replay] Xenon cycles per guest instruction: first run (as in the game) %.2f, warm (third run) %.2f",
                                ((double)jj->replayT1 - cal * (double)jj->replayEntries) * cyc / (double)(jj->replayInsns ? jj->replayInsns : 1),
                                ((double)jj->replayT3 - cal * (double)run3) * cyc / (double)(jj->replayInsns3 ? jj->replayInsns3 : 1));
                    }
                }
                {
                    static int s_dumpAt = -1;
                    CxJit *jj = s_sys.jit;
                    if (s_dumpAt < 0) s_dumpAt = IniInt("game:\\harissacube.ini", "jitdumpat", 0);
                    if (s_dumpAt > 0 && secs >= (double)s_dumpAt)
                    {
                        FILE *df;
                        s_dumpAt = 0;
                        if (jj->insnCount && (df = fopen(CacheFile("jitcounts.bin"), "wb")) != NULL)
                        {
                            fwrite(jj->insnCount, sizeof(u64), jj->insnCountNext, df);
                            fclose(df);
                            CX_INFO("[perf] jit: %u instruction counters written to cache\\jitcounts.bin", jj->insnCountNext);
                        }
                        if (jj->edgeTab && (df = fopen(CacheFile("jitedges.bin"), "wb")) != NULL)
                        {
                            u32 k, ne = 0;
                            for (k = 0; k < CX_JIT_EDGE_SIZE; k++)
                                if (jj->edgeTab[4 * k + 2])
                                {
                                    fwrite(jj->edgeTab + 4 * k, 4, 4, df);
                                    ne++;
                                }
                            fclose(df);
                            CX_INFO("[perf] jit: %u edges written to cache\\jitedges.bin", ne);
                        }
                        if (jj->dumpFile)
                        {
                            fclose((FILE *)jj->dumpFile);
                            jj->dumpFile = NULL;
                            CX_INFO("[perf] jit: block dump closed (cache\\jitdump.txt)");
                        }
                    }
                }
                if (s_flushAt > 0 && secs >= (double)s_flushAt)
                {
                    s_sys.jit->flushReq = 1;
                    s_flushAt = 0;
                    CX_INFO("[perf] jit: code flushed (jitflushat)");
                }
                if (g_cxRecomp)
                {
                    u64 rr, rs, rc, rb;
                    cx_rc_stats(&rr, &rs, &rc, &rb);
                    static int perfLines;
                    CX_INFO("[perf] recomp: %d roots, %llu runs, %llu slow-path accesses", cx_rc_game_roots(s_sys.gameId),
                            (unsigned long long)rr, (unsigned long long)rs);
                    if (g_cxRcTime && ++perfLines % 20 == 0)
                    {
                        cx_rc_time_report();
                        cx_rc_slow_report();
                    }
                }
                CX_INFO("[perf] jit: %llu blocks (%llu KB), %llu run, %llu native / %llu interpreted insns, "
                        "%llu helper calls, %llu interp steps, %llu invalidations, %llu flushes, %llu idle skips (%llu cycles), "
                        "%llu fastmem faults (%llu blocks compiled again)",
                        (unsigned long long)st->blocksCompiled, (unsigned long long)(st->codeBytes >> 10),
                        (unsigned long long)st->blocksRun, (unsigned long long)st->nativeInsns,
                        (unsigned long long)st->helperInsns, (unsigned long long)st->helperCalls,
                        (unsigned long long)st->interpSteps, (unsigned long long)st->invalidations,
                        (unsigned long long)st->flushes, (unsigned long long)st->idleSkips,
                        (unsigned long long)st->idleCycles, (unsigned long long)st->fmFaults,
                        (unsigned long long)st->fmRedo);
                CX_INFO("[perf] jit code back: %llu dropped blocks valid again (%llu at another address, %llu looked at with other words, "
                        "%.2f ms), %u KB of guest words kept; %u link records in use",
                        (unsigned long long)st->revived, (unsigned long long)st->revivedMoved, (unsigned long long)st->reviveMiss,
                        (double)st->ticksRevive / 50000.0, s_sys.jit->srcUsed >> 8, s_sys.jit->linkCount - s_sys.jit->linkFreeCount);
                if (s_sys.jit->codeDiag)
                {
                    static const char *const names[8] = { "other", "ARAM", "disc", "icbi", "cacheDMA", "ICFI", "EXI", "store" };
                    const CxJitCodeDiag *d = s_sys.jit->codeDiag;
                    char buf[512];
                    int len = 0, k;
                    buf[0] = 0;
                    for (k = 0; k < 8; k++)
                        if (d->calls[k] && len < (int)sizeof(buf) - 96)
                            len += _snprintf(buf + len, sizeof(buf) - len, " %s %llu/%llu/%llu/%.1f (%llu again)", names[k],
                                             (unsigned long long)d->calls[k], (unsigned long long)d->drops[k],
                                             (unsigned long long)(d->bytes[k] >> 10), (double)d->ticks[k] / 50000.0,
                                             (unsigned long long)d->sameBy[k]);
                    buf[sizeof(buf) - 1] = 0;
                    CX_INFO("[perf] code writes, totals (calls/blocks dropped/KB/ms, blocks compiled again from the same words):%s; "
                            "blocks compiled: %llu at a new pc, %llu same words same place, %llu same words another place, "
                            "%llu other words; page table changes: %llu pages, %llu whole; %llu blocks walked in page lists",
                            buf, (unsigned long long)d->again[0], (unsigned long long)d->again[1], (unsigned long long)d->again[2],
                            (unsigned long long)d->again[3], (unsigned long long)d->vmFlush[0], (unsigned long long)d->vmFlush[1],
                            (unsigned long long)d->pageWalk);
                }
                if (st->compiles)
                    CX_INFO("[perf] jit compile: %llu blocks, per block (time base ticks): first pass %llu, final pass %llu "
                            "(code cache flushes %llu), bookkeeping %llu, Gen resets %llu",
                            (unsigned long long)st->compiles, (unsigned long long)(st->ticksPass0 / st->compiles),
                            (unsigned long long)(st->ticksPass1 / st->compiles), (unsigned long long)(st->ticksIcache / st->compiles),
                            (unsigned long long)(st->ticksAdd / st->compiles), (unsigned long long)(st->ticksReset / st->compiles));
                if (st->compiles)
                {
                    const u64 *a = st->cpTicks[0], *f = st->cpTicks[1], n = st->compiles;
                    CX_INFO("[perf] jit compile stages per block: first pass setup %llu, -%llu, instructions + epilogue %llu; final pass "
                            "setup %llu, -%llu, instructions + epilogue %llu, cold stubs %llu, bookkeeping %llu",
                            (unsigned long long)(a[0] / n), (unsigned long long)(a[1] / n), (unsigned long long)(a[2] / n),
                            (unsigned long long)(f[0] / n), (unsigned long long)(f[1] / n), (unsigned long long)(f[2] / n),
                            (unsigned long long)(f[3] / n), (unsigned long long)((f[4] + f[5]) / n));
                }
                if (st->coldBlocks)
                    CX_INFO("[perf] jit cold code: %llu blocks, %llu slow paths, %llu KB = locked cache/TLB checks %llu KB + block "
                            "pointers %llu KB + descriptors %llu KB + link data %llu KB + rest",
                            (unsigned long long)st->coldBlocks, (unsigned long long)st->coldStubs,
                            (unsigned long long)(st->coldWords >> 8), (unsigned long long)(st->coldWordsL1 >> 8),
                            (unsigned long long)(st->coldWordsCur >> 8), (unsigned long long)(st->coldWordsDesc >> 8),
                            (unsigned long long)(st->coldWordsLink >> 8));
                CX_INFO("[perf] jit exits: %llu idle, %llu event, %llu other; idle not skipped: %llu pc moved, %llu helper, %llu event due",
                        (unsigned long long)st->exitIdle, (unsigned long long)st->exitEvent, (unsigned long long)st->exitOther,
                        (unsigned long long)st->idleNoSkip[0], (unsigned long long)st->idleNoSkip[1],
                        (unsigned long long)st->idleNoSkip[2]);
                if (s_sys.jit->diag)
                {
                    const u64 *f = st->chainFail2;
                    CX_INFO("[perf] jit diag: returns to C: %llu link requests, %llu poly misses, %llu idle, %llu unexplained, %llu dispatcher "
                            "(event %llu, stop %llu, context %llu [FP only %llu], empty slot %llu, other pc %llu, block context %llu "
                            "[FP only %llu], invalid %llu, event in block %llu, none %llu)",
                            (unsigned long long)st->diagExit[0], (unsigned long long)st->diagExit[1],
                            (unsigned long long)st->diagExit[2], (unsigned long long)st->diagExit[4],
                            (unsigned long long)st->diagExit[3], (unsigned long long)f[0], (unsigned long long)f[1], (unsigned long long)f[2],
                            (unsigned long long)st->chainFailFp[0], (unsigned long long)f[3], (unsigned long long)f[4],
                            (unsigned long long)f[5], (unsigned long long)st->chainFailFp[1], (unsigned long long)f[6],
                            (unsigned long long)f[7], (unsigned long long)f[8]);
                    CX_INFO("[perf] jit diag: exits to the dispatcher for good: vm %llu, FP only %llu, IR/DR %llu, BATs %llu, "
                            "FP target %llu, link table %llu, code memory %llu, other %llu; link requests left: flush %llu, "
                            "pc moved %llu, source invalid %llu, idle %llu, replay %llu; links %llu; inline caches armed %llu, missed %llu",
                            (unsigned long long)st->toChain[0], (unsigned long long)st->toChain[1], (unsigned long long)st->toChain[2],
                            (unsigned long long)st->toChain[3], (unsigned long long)st->toChain[4], (unsigned long long)st->toChain[5],
                            (unsigned long long)st->toChain[6], (unsigned long long)st->toChain[7], (unsigned long long)st->linkPend[0],
                            (unsigned long long)st->linkPend[1], (unsigned long long)st->linkPend[2], (unsigned long long)st->linkPend[3],
                            (unsigned long long)st->linkPend[4], (unsigned long long)st->links, (unsigned long long)st->icArmed,
                            (unsigned long long)s_sys.jit->icMiss);
                    CX_INFO("[perf] jit diag: locked cache/TLB stubs entered %llu, software TLB lookups there %llu (cumulative)",
                            (unsigned long long)s_sys.jit->l1StubRuns, (unsigned long long)s_sys.jit->vmStubRuns);
                }
                if (s_sys.jit->linkProf)
                    CX_INFO("[perf] jit linkprof: links run %llu straight, %llu moves, %llu loads, %llu entry loads; dispatcher %llu "
                            "entries, %llu chained; HLE runs %llu; return table %llu hits, %llu misses",
                            (unsigned long long)s_sys.jit->linkRun[0], (unsigned long long)s_sys.jit->linkRun[1],
                            (unsigned long long)s_sys.jit->linkRun[2], (unsigned long long)s_sys.jit->linkRun[3],
                            (unsigned long long)s_sys.jit->chainRun[0], (unsigned long long)s_sys.jit->chainRun[1],
                            (unsigned long long)s_sys.jit->hleRuns, (unsigned long long)s_sys.jit->retRun[0],
                            (unsigned long long)s_sys.jit->retRun[1]);
                CX_INFO("[perf] idle skips ended by DEC %llu VI %llu DI %llu SI %llu AI %llu DSP %llu ARAM %llu ADMA %llu PE %llu STOP %llu; chained %llu; through a getter %llu loops, %llu skips; ARAM polls skipped %llu (%llu cycles), idle yields %llu (%llu cycles), wait loops %llu (%llu cycles, %llu out at the head); memcpy HLE %llu (%llu KB, %llu through the page table), to the guest %llu (address) %llu (code); sqrt HLE %llu, 64-bit divisions %llu; host flushes %llu lines, %llu loops",
                        (unsigned long long)st->idleWake[0], (unsigned long long)st->idleWake[1], (unsigned long long)st->idleWake[2],
                        (unsigned long long)st->idleWake[3], (unsigned long long)st->idleWake[4], (unsigned long long)st->idleWake[5],
                        (unsigned long long)st->idleWake[6], (unsigned long long)st->idleWake[7], (unsigned long long)st->idleWake[8],
                        (unsigned long long)st->idleWake[11], (unsigned long long)st->idleChained,
                        (unsigned long long)st->idleCallLoops, (unsigned long long)st->idleCallSkips,
                        (unsigned long long)st->pollSkips, (unsigned long long)st->pollCycles,
                        (unsigned long long)st->yieldSkips, (unsigned long long)st->yieldCycles,
                        (unsigned long long)st->waitSkips, (unsigned long long)st->waitCycles, (unsigned long long)st->waitLeaves,
                        (unsigned long long)st->memcpyCalls,
                        (unsigned long long)(st->memcpyBytes >> 10), (unsigned long long)st->memcpyVm, (unsigned long long)st->memcpyGuest,
                        (unsigned long long)st->memcpyCode, (unsigned long long)st->sqrtCalls, (unsigned long long)st->div64Calls,
                        (unsigned long long)g_cxGpuFlushLines, (unsigned long long)st->flushLoops);
                if (st->pollCharged || st->yieldIdleSeen)
                    CX_INFO("[perf] repeated hardware polls charged %llu (%llu cycles); yields with nobody else ready, yield idle off: %llu",
                            (unsigned long long)st->pollCharged, (unsigned long long)st->pollChargeCycles,
                            (unsigned long long)st->yieldIdleSeen);
                if (st->spinHist[0] + st->spinHist[1] + st->spinHist[2] + st->spinHist[3] + st->spinHist[4] + st->spinHist[5])
                    CX_INFO("[perf] spinning loop turns by cycles: <2K %llu, <4K %llu, <8K %llu, <16K %llu, <64K %llu, more %llu",
                            (unsigned long long)st->spinHist[0], (unsigned long long)st->spinHist[1], (unsigned long long)st->spinHist[2],
                            (unsigned long long)st->spinHist[3], (unsigned long long)st->spinHist[4], (unsigned long long)st->spinHist[5]);
                if (st->mutexCalls)
                    CX_INFO("[perf] mutex calls done natively: %llu", (unsigned long long)st->mutexCalls);
                if (st->nativeLoops || st->nativeLoopRefused)
                    CX_INFO("[perf] game loops run natively: %llu (%llu iterations), %llu refused", (unsigned long long)st->nativeLoops,
                            (unsigned long long)st->nativeLoopIters, (unsigned long long)st->nativeLoopRefused);
                if (st->ndJudgeCalls)
                    CX_INFO("[perf] list searches done natively: %llu (%llu nodes walked, %llu for no process not walked)",
                            (unsigned long long)st->ndJudgeCalls, (unsigned long long)st->ndJudgeNodes,
                            (unsigned long long)st->ndJudgeSkips);
                {
                    extern u64 g_cxExiXfers[3][8][2];
                    char eb[256];
                    int ech, ecs, en = 0;
                    eb[0] = 0;
                    for (ech = 0; ech < 3; ech++)
                        for (ecs = 0; ecs < 8; ecs++)
                            if ((g_cxExiXfers[ech][ecs][0] || g_cxExiXfers[ech][ecs][1]) && en < 200)
                                en += _snprintf(eb + en, sizeof(eb) - en, " %d/%d:%llu+%llu", ech, ecs,
                                                (unsigned long long)g_cxExiXfers[ech][ecs][0], (unsigned long long)g_cxExiXfers[ech][ecs][1]);
                    CX_INFO("[perf] exi transfers (channel/chip select: immediate+DMA):%s", eb);
                }
                {
                    u64 tbNow = MftbClock(), tbDelta = tbNow - tb0;
                    u64 dCompile = st->ticksCompile - prev.ticksCompile, dRun = st->ticksRun - prev.ticksRun;
                    u64 dHelper = st->ticksHelper - prev.ticksHelper, dEvents = st->ticksEvents - prev.ticksEvents;
                    u64 dInterp = st->ticksInterp - prev.ticksInterp;
                    double all = (double)tbDelta / 100.0;
                    double emu = (double)emuQpc / (dt * (double)f.QuadPart) * 100.0;
                    s_dbg.haveJit = 1;
                    s_dbg.emu = emu;
                    s_dbg.compile = (double)dCompile / all;
                    s_dbg.blocks = (double)dRun / all;
                    s_dbg.helper = (double)dHelper / all;
                    s_dbg.events = (double)dEvents / all;
                    s_dbg.interp = (double)dInterp / all;
                    CX_INFO("[perf] time: emulation %.1f%% = compile %.1f%% + blocks %.1f%% (helper %.1f%%) + events %.1f%% "
                            "+ interp steps %.1f%% + rest; time base %.2f MHz",
                            emu, (double)dCompile / all, (double)dRun / all, (double)dHelper / all, (double)dEvents / all,
                            (double)dInterp / all, (double)tbDelta / dt / 1e6);
                    {
                        extern u64 g_cxEventCount[CX_EV_COUNT], g_cxEventTicks[CX_EV_COUNT];
                        static u64 pc[CX_EV_COUNT], pt[CX_EV_COUNT];
                        static const char *nm[CX_EV_COUNT] = { "DEC", "VI", "DI", "SI", "AI", "DSP", "ARAM", "ADMA", "PE", "CARD_A", "CARD_B/IPC", "STOP" };
                        char line[512];
                        int e, o = 0;
                        u64 sum = 0;
                        for (e = 0; e < CX_EV_COUNT; e++)
                        {
                            u64 dc = g_cxEventCount[e] - pc[e], dtk = g_cxEventTicks[e] - pt[e];
                            sum += dtk;
                            if (dc && o < 440) o += _snprintf(line + o, sizeof(line) - o, " %s %llu (%.2f%%)", nm[e], (unsigned long long)dc, (double)dtk / all);
                            pc[e] = g_cxEventCount[e];
                            pt[e] = g_cxEventTicks[e];
                        }
                        line[o < (int)sizeof(line) ? o : (int)sizeof(line) - 1] = 0;
                        CX_INFO("[perf] events by kind (handlers %.2f%% of %.2f%%):%s", (double)sum / all, (double)dEvents / all, line);
                    }
                    CX_INFO("[perf] slow paths: %llu hardware stores + %llu gather bursts (%.2f%% in the calls), %llu hardware loads, %llu "
                            "interpreter calls from blocks (helper total %.2f%%), %llu links",
                            (unsigned long long)(st->ioStores - prev.ioStores),
                            (unsigned long long)(st->gatherBursts - prev.gatherBursts),
                            (double)(st->ticksIoStores - prev.ticksIoStores) / all,
                            (unsigned long long)(st->ioLoads - prev.ioLoads),
                            (unsigned long long)(st->helperCalls - prev.helperCalls), (double)dHelper / all,
                            (unsigned long long)st->links);
                    {
                        char line[512];
                        u32 used[CX_JIT_IOHIST] = { 0 }, n, k, pos = 0;
                        for (n = 0; n < 10; n++)
                        {
                            u32 best = CX_JIT_IOHIST;
                            for (k = 0; k < CX_JIT_IOHIST; k++)
                                if (!used[k] && st->ioHistN[k] - prev.ioHistN[k] &&
                                    (best == CX_JIT_IOHIST || st->ioHistTicks[k] - prev.ioHistTicks[k] > st->ioHistTicks[best] - prev.ioHistTicks[best]))
                                    best = k;
                            if (best == CX_JIT_IOHIST) break;
                            used[best] = 1;
                            pos += _snprintf(line + pos, sizeof(line) - pos, " %08X x%llu %.2f%%", st->ioHistAddr[best],
                                             (unsigned long long)(st->ioHistN[best] - prev.ioHistN[best]),
                                             (double)(st->ioHistTicks[best] - prev.ioHistTicks[best]) / all);
                            if (pos >= sizeof(line) - 64) break;
                        }
                        line[pos] = 0;
                        CX_INFO("[perf] hardware accesses by address (+1: loads):%s", line);
                        {
                            extern u64 g_cxGatherTicks[4], g_cxGatherDirect, g_cxGatherInPlace;
                            static u64 pg[4], pDirect, pInPlace;
                            u64 calls = g_cxGatherTicks[3] - pg[3];
                            CX_INFO("[perf] gather drains: %llu (%llu direct, %llu in place), bursts to the FIFO %.2f%%, GPU run %.2f%% (hand-off %.2f%%), %.0f cycles a drain",
                                    (unsigned long long)calls, (unsigned long long)(g_cxGatherDirect - pDirect),
                                    (unsigned long long)(g_cxGatherInPlace - pInPlace),
                                    (double)(g_cxGatherTicks[0] - pg[0]) / all,
                                    (double)(g_cxGatherTicks[1] - pg[1]) / all, (double)(g_cxGatherTicks[2] - pg[2]) / all,
                                    calls ? (double)(g_cxGatherTicks[0] - pg[0] + g_cxGatherTicks[1] - pg[1]) * 64.0 / (double)calls : 0.0);
                            memcpy(pg, g_cxGatherTicks, sizeof(pg));
                            pDirect = g_cxGatherDirect;
                            pInPlace = g_cxGatherInPlace;
                        }
                    }
                    CX_INFO("[perf] code-line stores: %llu (%llu dropped a block), %.2f%% of the time in the call",
                            (unsigned long long)(st->codeStores - prev.codeStores),
                            (unsigned long long)(st->codeStoreInvals - prev.codeStoreInvals),
                            (double)(st->ticksCodeStores - prev.ticksCodeStores) / all);
                    {
                        static u64 pTicks, pFifo, pLists, pRetries, pCmds;
                        const CxGPU *gp = &s_sys.gpu;
                        if (gp->commands < pCmds) pTicks = pFifo = pLists = pRetries = pCmds = 0;
                        CX_INFO("[perf] gpu: parsing %.2f%%, %llu KB from the FIFO, %llu KB from display lists, "
                                "%llu commands, %llu incomplete",
                                (double)(gp->ticksParse - pTicks) / all, (unsigned long long)((gp->fifoBytes - pFifo) >> 10),
                                (unsigned long long)((gp->listBytes - pLists) >> 10),
                                (unsigned long long)(gp->commands - pCmds), (unsigned long long)(gp->retries - pRetries));
                        pTicks = gp->ticksParse;
                        pFifo = gp->fifoBytes;
                        pLists = gp->listBytes;
                        pRetries = gp->retries;
                        pCmds = gp->commands;
                    }
                    if (split)
                    {
                        const CxGPU *rg = &s_rt.ring.rs->gpu;
                        u64 t = rg->ticksParse;
                        static u64 pLists, pFeed, pPipe, pVert, pBack;
                        s_dbg.haveRender = 1;
                        s_dbg.render = (double)(t - renderTicks) / all;
                        s_dbg.pipes = (double)(rg->ticksPipe - pPipe) / all;
                        s_dbg.vertices = (double)(rg->ticksVertices - pVert) / all;
                        s_dbg.backend = (double)(rg->ticksBackend - pBack) / all;
                        CX_INFO("[perf] render thread: busy %.1f%% (pipes %.1f%%, vertices %.1f%%, backend %.1f%%), ring full %llu times, "
                                "%ld faults; CPU side: lists walked %.2f%%, copied %.2f%%", (double)(t - renderTicks) / all,
                                (double)(rg->ticksPipe - pPipe) / all, (double)(rg->ticksVertices - pVert) / all,
                                (double)(rg->ticksBackend - pBack) / all, (unsigned long long)s_rt.ring.producerWaits,
                                (long)s_rt.faults, (double)(s_rt.ring.ticksLists - pLists) / all,
                                (double)(s_rt.ring.ticksFeed - pFeed) / all);
                        if (g_cxPeSync)
                        {
                            static u64 pN, pP, pD, pB, pM;
                            u64 n = g_cxPeSyncs - pN, f = n - (g_cxPeMarks - pM);
                            CX_INFO("[perf] peSync: %llu syncs (%llu up to a marker), parse thread %.1f%%, waits %.1f%%, %.0f bytes left a full sync",
                                    (unsigned long long)n, (unsigned long long)(g_cxPeMarks - pM), (double)(g_cxPeSyncParse - pP) / all,
                                    (double)(g_cxPeSyncDrain - pD) / all, f ? (double)(g_cxPeSyncBytes - pB) / f : 0.0);
                            pN = g_cxPeSyncs; pP = g_cxPeSyncParse; pD = g_cxPeSyncDrain; pB = g_cxPeSyncBytes; pM = g_cxPeMarks;
                        }
                        if (g_cxGpuLate)
                        {
                            static u64 lN, lE, lI, lM;
                            CX_INFO("[perf] late GPU events: %llu put off (%llu looks), waited for %llu (CPU idle) + %llu (too late)",
                                    (unsigned long long)(g_cxGpuLateEvents - lE), (unsigned long long)(g_cxGpuLateN - lN),
                                    (unsigned long long)(g_cxGpuLateIdle - lI), (unsigned long long)(g_cxGpuLateMax - lM));
                            lN = g_cxGpuLateN; lE = g_cxGpuLateEvents; lI = g_cxGpuLateIdle; lM = g_cxGpuLateMax;
                        }
                        if (g_cxPeSync & 4)
                        {
                            static u64 pW, pT;
                            CX_INFO("[perf] peSync 4: %llu waits for the render thread before a rewrite, %.1f%%",
                                    (unsigned long long)(g_cxPeDrawnWaits - pW), (double)(g_cxPeDrawnTicks - pT) / all);
                            pW = g_cxPeDrawnWaits; pT = g_cxPeDrawnTicks;
                        }
                        {
                            static u64 pv[8];
                            u64 v[8], dd;
                            memcpy(v, g_cxGxTicks, sizeof(v));
                            dd = v[2] - pv[2] ? v[2] - pv[2] : 1;
                            CX_INFO("[perf] vertices: preparation %.1f%%, loader + indices %.1f%%; %llu draws, %.1f vertices each, "
                                    "%.0f + %.0f time base ticks a draw (loader alone %.0f, copy %.0f); %llu keys and %llu loaders rebuilt; %llu interpreted loader draws (total)",
                                    (double)(v[0] - pv[0]) / all, (double)(v[1] - pv[1]) / all, (unsigned long long)(v[2] - pv[2]),
                                    (double)(v[3] - pv[3]) / (double)dd, (double)(v[0] - pv[0]) / (double)dd,
                                    (double)(v[1] - pv[1]) / (double)dd, (double)(v[6] - pv[6]) / (double)dd, (double)(v[7] - pv[7]) / (double)dd, (unsigned long long)(v[4] - pv[4]),
                                    (unsigned long long)(v[5] - pv[5]), (unsigned long long)g_cxGxInterpDraws);
                            memcpy(pv, v, sizeof(v));
                            {
                                static u64 ps[8];
                                CX_INFO("[perf] draws seen: %llu with skipped vertices, %llu points/lines (%llu in lists), %llu z freeze, %llu in lists",
                                        (unsigned long long)(g_cxGxSeen[0] - ps[0]), (unsigned long long)(g_cxGxSeen[1] - ps[1]),
                                        (unsigned long long)(g_cxGxSeen[2] - ps[2]), (unsigned long long)(g_cxGxSeen[3] - ps[3]),
                                        (unsigned long long)(g_cxGxSeen[4] - ps[4]));
                                memcpy(ps, g_cxGxSeen, sizeof(ps));
                                {
                                    static u64 pc[8];
                                    u64 *c = g_cxGxCapFail;
                                    CX_INFO("[perf] list captures given up: layout %llu, size %llu, points/lines %llu, mixed %llu, parsed %llu, "
                                            "culled %llu, nothing drawn %llu, other %llu (last %02X %02X)", (unsigned long long)(c[0] - pc[0]),
                                            (unsigned long long)(c[1] - pc[1]), (unsigned long long)(c[2] - pc[2]), (unsigned long long)(c[3] - pc[3]),
                                            (unsigned long long)(c[4] - pc[4]), (unsigned long long)(c[5] - pc[5]), (unsigned long long)(c[6] - pc[6]),
                                            (unsigned long long)(c[7] - pc[7]), (u32)g_cxGxSeen[5], (u32)g_cxGxSeen[6]);
                                    memcpy(pc, c, sizeof(pc));
                                }
                            }
                        }
                        if (s_dt.thread)
                        {
                            static u64 dBusy, dMails, dWaits, dKicks, dKickT, dWaitT, dSyncs, dSyncW;
                            s_dbg.haveDsp = 1;
                            s_dbg.dsp = (double)(s_dt.w.ticks - dBusy) / all;
                            s_dbg.dspWait = (double)(s_dt.w.waitTicks - dWaitT) / all;
                            CX_INFO("[perf] DSP thread: busy %.1f%%, %llu mails, the CPU waited for it %llu times (full syncs %llu, %llu waited), woke it %llu times (%.2f%%), %ld faults; waits %.2f%%",
                                    (double)(s_dt.w.ticks - dBusy) / all, (unsigned long long)(s_dt.w.mails - dMails),
                                    (unsigned long long)(s_dt.w.waits - dWaits), (unsigned long long)(s_dt.w.syncs - dSyncs),
                                    (unsigned long long)(s_dt.w.syncWaits - dSyncW), (unsigned long long)(s_dt.w.kicks - dKicks),
                                    (double)(s_kickTicks[1] - dKickT) / all, (long)s_dt.faults,
                                    (double)(s_dt.w.waitTicks - dWaitT) / all);
                            dWaitT = s_dt.w.waitTicks;
                            dSyncs = s_dt.w.syncs;
                            dSyncW = s_dt.w.syncWaits;
                            dBusy = s_dt.w.ticks;
                            dMails = s_dt.w.mails;
                            dWaits = s_dt.w.waits;
                            dKicks = s_dt.w.kicks;
                            dKickT = s_kickTicks[1];
                        }
                        if (g_cxZeldaProf.on)
                        {
                            static CxZeldaProf zl;
                            const CxZeldaProf *z = &g_cxZeldaProf;
                            double sec = all * 100.0 / 49.875e6;
                            CX_INFO("[perf] Zelda renderer %%: prepare %.2f, finalize %.2f, fetch %.2f, download %.2f, resample %.2f, filters %.2f, "
                                    "mix %.2f, store %.2f; per s: frames %.0f, VPBs %.0f, played %.0f (AFC %.0f, PCM %.0f, stream %.0f, synth %.0f, Dolby %.0f)",
                                    (z->t[0] - zl.t[0]) / all, (z->t[1] - zl.t[1]) / all, (z->t[2] - zl.t[2]) / all, (z->t[3] - zl.t[3]) / all,
                                    (z->t[4] - zl.t[4]) / all, (z->t[5] - zl.t[5]) / all, (z->t[6] - zl.t[6]) / all, (z->t[7] - zl.t[7]) / all,
                                    (z->n[0] - zl.n[0]) / sec, (z->n[1] - zl.n[1]) / sec, (z->n[2] - zl.n[2]) / sec, (z->n[3] - zl.n[3]) / sec,
                                    (z->n[4] - zl.n[4]) / sec, (z->n[5] - zl.n[5]) / sec, (z->n[6] - zl.n[6]) / sec, (z->n[7] - zl.n[7]) / sec);
                            zl = *z;
                        }
                        if (s_pt.thread)
                        {
                            static u64 pBusy, pChunks, pBytes, pWaits, pKicks, pKickT;
                            u64 busy = s_pt.p.ps->gpu.ticksParse;
                            s_dbg.haveParse = 1;
                            s_dbg.parse = (double)(busy - pBusy) / all;
                            CX_INFO("[perf] parse thread: busy %.1f%%, %llu chunks (%llu KB), the CPU waited for it %llu times, woke it %llu times (%.2f%%), %ld faults",
                                    (double)(busy - pBusy) / all, (unsigned long long)(s_pt.p.chunks - pChunks),
                                    (unsigned long long)((s_pt.p.bytes - pBytes) >> 10),
                                    (unsigned long long)(s_pt.p.cpuWaits - pWaits), (unsigned long long)(s_pt.p.kicks - pKicks),
                                    (double)(s_kickTicks[0] - pKickT) / all, (long)s_pt.faults);
                            pKicks = s_pt.p.kicks;
                            pKickT = s_kickTicks[0];
                            pBusy = busy;
                            pChunks = s_pt.p.chunks;
                            pBytes = s_pt.p.bytes;
                            pWaits = s_pt.p.cpuWaits;
                        }
                        if (g_cxGxDrawTiming)
                        {
                            static u64 pT[CX_RTC_COUNT], pC[CX_RTC_COUNT];
                            static const char *const nm[CX_RTC_COUNT] = { "draws", "bp", "bp copy", "bp tex", "cp", "xf", "xf idx",
                                                                          "list calls", "other", "presents", "specials" };
                            char b[512];
                            int o = 0, i;
                            for (i = 0; i < CX_RTC_COUNT && o < (int)sizeof(b) - 48; i++)
                                o += _snprintf(b + o, sizeof(b) - 1 - o, "%s%s %.1f%% %lluK", i ? ", " : "", nm[i],
                                               (double)(g_cxRtcTicks[i] - pT[i]) / all,
                                               (unsigned long long)((g_cxRtcCount[i] - pC[i]) / 1000));
                            b[sizeof(b) - 1] = 0;
                            CX_INFO("[perf] render thread by command: %s", b);
                            memcpy(pT, g_cxRtcTicks, sizeof(pT));
                            memcpy(pC, g_cxRtcCount, sizeof(pC));
                            {
                                static u64 lT[CX_RTC_COUNT], lC[CX_RTC_COUNT];
                                for (o = 0, i = 0; i < CX_RTC_OTHER + 1 && o < (int)sizeof(b) - 48; i++)
                                    o += _snprintf(b + o, sizeof(b) - 1 - o, "%s%s %.1f%% %lluK", i ? ", " : "", nm[i],
                                                   (double)(g_cxRtlTicks[i] - lT[i]) / all,
                                                   (unsigned long long)((g_cxRtlCount[i] - lC[i]) / 1000));
                                b[sizeof(b) - 1] = 0;
                                CX_INFO("[perf] render thread inside lists: %s", b);
                                memcpy(lT, g_cxRtlTicks, sizeof(lT));
                                memcpy(lC, g_cxRtlCount, sizeof(lC));
                            }
                        }
                        pPipe = rg->ticksPipe;
                        pVert = rg->ticksVertices;
                        pBack = rg->ticksBackend;
                        if (s_q2.thread)
                        {
                            static u64 pR2, pW2, pN2, pBy[Q2W_COUNT];
                            u64 r2 = s_q2.ticksBusy, w2 = s_q2.waitTicks, n2 = s_q2.waits, by[Q2W_COUNT];
                            memcpy(by, s_q2.drainsBy, sizeof(by));
                            CX_INFO("[perf] render2 (Direct3D): %s (%llu switches), busy %.1f%%, the render thread waited %.1f%% (%llu spins on a "
                                    "full queue; calls waited for: %llu list stores, %llu big draws, %llu TMEM, %llu other), "
                                    "%ld faults", s_q2.active ? "on" : "off", (unsigned long long)s_q2.switches,
                                    (double)(r2 - pR2) / all, (double)(w2 - pW2) / all,
                                    (unsigned long long)(n2 - pN2), (unsigned long long)(by[Q2W_STORE] - pBy[Q2W_STORE]),
                                    (unsigned long long)(by[Q2W_BIG] - pBy[Q2W_BIG]), (unsigned long long)(by[Q2W_TMEM] - pBy[Q2W_TMEM]),
                                    (unsigned long long)(by[Q2W_OTHER] - pBy[Q2W_OTHER]), s_q2.faults);
                            pR2 = r2;
                            pW2 = w2;
                            pN2 = n2;
                            memcpy(pBy, by, sizeof(pBy));
                        }
                        renderTicks = t;
                        pLists = s_rt.ring.ticksLists;
                        pFeed = s_rt.ring.ticksFeed;
                    }
                    if (g_cxGxVCache)
                    {
                        static u64 pH, pM;
                        CX_INFO("[perf] vertex cache (rtvcache): %llu hits, %llu misses", (unsigned long long)(g_cxGxVCacheHits - pH),
                                (unsigned long long)(g_cxGxVCacheMisses - pM));
                        pH = g_cxGxVCacheHits;
                        pM = g_cxGxVCacheMisses;
                    }
                    {
                        extern int g_cxDlSkip;
                        extern u64 g_cxDlDraws, g_cxDlSkipped, g_cxDlCalls, g_cxDlKnown, g_cxDlAllDraws;
                        static u64 a0, b0, c0, d0, e0;
                        if (g_cxDlSkip)
                            CX_INFO("[perf] display lists: %llu draws, %llu in lists, %llu skipped; %llu list calls, %llu of lists seen before",
                                    (unsigned long long)(g_cxDlAllDraws - a0), (unsigned long long)(g_cxDlDraws - b0),
                                    (unsigned long long)(g_cxDlSkipped - c0), (unsigned long long)(g_cxDlCalls - d0),
                                    (unsigned long long)(g_cxDlKnown - e0));
                        a0 = g_cxDlAllDraws; b0 = g_cxDlDraws; c0 = g_cxDlSkipped; d0 = g_cxDlCalls; e0 = g_cxDlKnown;
                        {
                            extern int g_cxDlCache;
                            extern u64 g_cxDlcStat[16];
                            static u64 q[16];
                            if (g_cxDlCache)
                                CX_INFO("[perf] display list cache: %llu replays, %llu captures, %llu capture failures, %llu list/state "
                                        "changes (%llu same list, %llu slot taken), %llu array changes, %llu dropped, %llu not cacheable "
                                        "(%llu material, %llu small, %llu refused before; failed captures %llu, not geometry %llu), %llu refused, %llu paused",
                                        (unsigned long long)(g_cxDlcStat[0] - q[0]), (unsigned long long)(g_cxDlcStat[1] - q[1]),
                                        (unsigned long long)(g_cxDlcStat[2] - q[2]), (unsigned long long)(g_cxDlcStat[3] - q[3]),
                                        (unsigned long long)(g_cxDlcStat[8] - q[8]), (unsigned long long)(g_cxDlcStat[9] - q[9]),
                                        (unsigned long long)(g_cxDlcStat[4] - q[4]), (unsigned long long)(g_cxDlcStat[5] - q[5]),
                                        (unsigned long long)(g_cxDlcStat[6] - q[6]), (unsigned long long)(g_cxDlcStat[10] - q[10]),
                                        (unsigned long long)(g_cxDlcStat[11] - q[11]), (unsigned long long)(g_cxDlcStat[12] - q[12]),
                                        (unsigned long long)(g_cxDlcStat[13] - q[13]), (unsigned long long)(g_cxDlcStat[14] - q[14]),
                                        (unsigned long long)(g_cxDlcStat[7] - q[7]), (unsigned long long)(g_cxDlcStat[15] - q[15]));
                            memcpy(q, g_cxDlcStat, sizeof(q));
                            {
                                extern u32 g_cxPhasePc[], g_cxPhaseN;
                                extern u8 g_cxPhaseKind[];
                                extern u64 g_cxPhaseStat[][3];
                                static u64 pq[48][3];
                                char pl[600];
                                u32 pk, pn = 0, pc = 0;
                                for (pk = 0; pk < g_cxPhaseN && pk < 48; pk++)
                                {
                                    if (g_cxPhaseKind[pk] != 2)
                                    {
                                        pn += (u32)sprintf(pl + pn, " %s%08X:%llu/%.1f/%.1f", g_cxPhaseKind[pk] ? "+" : "", g_cxPhasePc[pk],
                                                           (unsigned long long)(g_cxPhaseStat[pk][0] - pq[pk][0]),
                                                           (double)(g_cxPhaseStat[pk][1] - pq[pk][1]) / 49875.0,
                                                           (double)(g_cxPhaseStat[pk][2] - pq[pk][2]) / 1e6);
                                        pc++;
                                    }
                                    if (pn && (pc == 8 || pk + 1 == g_cxPhaseN))
                                    {
                                        CX_INFO("[perf] phases (n/ms/Mcycles):%s", pl);
                                        pn = pc = 0;
                                    }
                                }
                                if (g_cxPhaseN) memcpy(pq, g_cxPhaseStat, sizeof(pq));
                            }
                            {
                                extern u64 g_cxDlcHashStat[4];
                                static u64 hq[4];
                                if (g_cxDlCache)
                                    CX_INFO("[perf] display list hashing: %llu KB of lists, %llu KB of arrays; time base ticks (drawtiming=1): %llu + %llu",
                                            (unsigned long long)((g_cxDlcHashStat[0] - hq[0]) >> 10), (unsigned long long)((g_cxDlcHashStat[1] - hq[1]) >> 10),
                                            (unsigned long long)(g_cxDlcHashStat[2] - hq[2]), (unsigned long long)(g_cxDlcHashStat[3] - hq[3]));
                                memcpy(hq, g_cxDlcHashStat, sizeof(hq));
                            }
                        }
                        if (g_cxDlSkip == 3)
                        {
                            extern void cx_gpu_dlprof_line(char *out, u32 cap);
                            static char dl[1024];
                            cx_gpu_dlprof_line(dl, sizeof(dl));
                            CX_INFO("[perf] dlprof: %s", dl);
                        }
                    }
                    if (gx)
                    {
                        XbGxStats gs;
                        xb_gx_stats(gx, &gs, 1);
                        s_dbg.present = (double)gs.tPresent / all;
                        s_dbg.swap = (double)gs.tSwap / all;
                        s_dbg.calls = (double)gs.tCall / all;
                        s_dbg.copies = (double)gs.tCopy / all;
                        s_dbg.draws = gs.draws;
                        s_dbg.drawCalls = gs.drawCalls;
                        s_dbg.textureHits = gs.textureCacheHits;
                        s_dbg.textureMisses = gs.textureCacheMisses;
                        s_dbg.textureFastHits = gs.textureCacheFastHits;
                        s_dbg.textureRefreshes = gs.textureCacheRefreshes;
                        s_dbg.textureUpdates = gs.textureCacheUpdates;
                        s_dbg.textureEvictions = gs.textureCacheEvictions;
                        s_dbg.textureEntries = gs.textureCacheEntries;
                        s_dbg.textureUploads = gs.textureUploads;
                        s_dbg.drawSubmit = (double)gs.tCall / all;
                        s_dbg.textureBind = (double)gs.tTexture / all;
                        s_dbg.textureDecode = (double)gs.tDecode / all;
                        s_dbg.haveXenos = 1;
                        CX_INFO("[perf] xgx: %u draws (%u calls, %u vertices), %u presents, %u XFB (%u filtered) + %u EFB copies (%u "
                                "sampled, %u into textures, %u of the depth), %u textures uploaded, %u shaders (%u failed); draws %.1f%% (textures %.1f%%, "
                                "decoding %.1f%%)",
                                gs.draws, gs.drawCalls, gs.vertices, gs.presents, gs.xfbCopies, gs.xfbFiltered, gs.efbCopies, gs.efbCopyHits, gs.efbCopyParts, gs.efbCopyDepth,
                                gs.textureUploads, gs.shaderCompiles, gs.shaderFails, (double)gs.tDraw / all,
                                (double)gs.tTexture / all, (double)gs.tDecode / all);
                        {
                            u32 requests = gs.textureCacheHits + gs.textureCacheMisses;
                            CX_INFO("[perf] xgx texture cache: %u hits, %u misses, %u fast hits, %.1f%% hit rate; %u refreshes, "
                                    "%u updates, %u evictions, %u live entries",
                                    gs.textureCacheHits, gs.textureCacheMisses, gs.textureCacheFastHits,
                                    requests ? (double)gs.textureCacheHits * 100.0 / (double)requests : 0.0,
                                    gs.textureCacheRefreshes, gs.textureCacheUpdates, gs.textureCacheEvictions, gs.textureCacheEntries);
                            CX_INFO("[perf] xgx timing: texture bind %.1f%%, texture decode %.1f%%, draw submit %.1f%%, Present wait %.1f%% "
                                    "(CPU-side timers; no per-draw GPU timestamp query)",
                                    (double)gs.tTexture / all, (double)gs.tDecode / all, (double)gs.tCall / all, (double)gs.tSwap / all);
                        }
                        if (gs.dlcStores || gs.dlcFullV || gs.dlcFullI || gs.dlcTooBig)
                            CX_INFO("[perf] xgx dl store: %u lists stored (%u KB of vertices, %u vertex bytes on average, %u indices), "
                                    "full %u (vertices) + %u (indices), %u too big, %u pauses",
                                    gs.dlcStores, gs.dlcStoreKB, gs.dlcStores ? gs.dlcStrides / gs.dlcStores : 0, gs.dlcStoreIdx,
                                    gs.dlcFullV, gs.dlcFullI, gs.dlcTooBig, gs.dlcPauses);
                        CX_INFO("[perf] xgx parts: draws %.1f%% = batch setup %.1f%% + draw calls %.1f%% + vertex constants %.1f%% "
                                "+ appends %.1f%% + rest; EFB copies %.1f%%; presents %.1f%% (Present %.1f%%)",
                                (double)(gs.tDraw > gs.tFlushed ? gs.tDraw - gs.tFlushed : 0) / all, (double)gs.tSetup / all, (double)gs.tCall / all,
                                (double)gs.tConsts / all, (double)gs.tAppend / all, (double)gs.tCopy / all, (double)gs.tPresent / all, (double)gs.tSwap / all);
                        CX_INFO("[perf] xgx calls: ring room %.1f%% + copy %.1f%% + submit %.1f%% (rtdrawmode=1); %u KB copied; "
                                "GPU done with the batches of 16 calls before: %u of %u probes; %u big draws in pieces",
                                (double)gs.tBegin / all, (double)gs.tFill / all, (double)gs.tEnd / all, (u32)(gs.callBytes >> 10),
                                gs.fenceDone, gs.fenceProbes, gs.upSplits);
                        CX_INFO("[perf] xgx batch ends: matrices %u, normals %u, lights %u, c136-c175 %u, decode %u, key %u, "
                                "pixel state %u, room %u; TLUT %u, CPU draws %u, copies %u, presents %u", gs.breaks[0], gs.breaks[1],
                                gs.breaks[2], gs.breaks[3], gs.breaks[4], gs.breaks[5], gs.breaks[6], gs.breaks[7], gs.breaks[8],
                                gs.breaks[9], gs.breaks[10], gs.breaks[11]);
                        if (g_cxGxMerge)
                            CX_INFO("[perf] gxmerge: %u draws joined a batch; not: other matrix rows %u, normal rows %u, other constants %u, "
                                    "texgen matrix %u, palette full %u", gs.merged, gs.mergeFail[0], gs.mergeFail[1], gs.mergeFail[2],
                                    gs.mergeFail[3], gs.mergeFail[4]);
                        if (g_cxGxFetch)
                        {
                            static u64 pf[4];
                            u64 v[4];
                            memcpy(v, g_cxGxFetchStats, sizeof(v));
                            static u64 pt[4];
                            u64 t[4];
                            memcpy(t, g_cxGxFetchTicks, sizeof(t));
                            CX_INFO("[perf] gpufetch: %llu draws fetched by the GPU (%llu vertices), %llu not eligible, %llu refused; "
                                    "layouts %.1f%%, index scans %.1f%%, backend begin %.1f%%, copy + indices %.1f%%",
                                    (unsigned long long)(v[0] - pf[0]), (unsigned long long)(v[3] - pf[3]),
                                    (unsigned long long)(v[1] - pf[1]), (unsigned long long)(v[2] - pf[2]),
                                    (double)(t[0] - pt[0]) / all, (double)(t[1] - pt[1]) / all, (double)(t[2] - pt[2]) / all,
                                    (double)(t[3] - pt[3]) / all);
                            memcpy(pt, t, sizeof(t));
                            memcpy(pf, v, sizeof(v));
                        }
                        if (g_gxKeyDiff)
                            CX_INFO("[perf] xgx key breaks by field: inputs %u, texgens %u, channels %u, colour %u, alpha %u, texInfo %u, "
                                    "postNormalize %u, dualTex %u, projOrtho %u, pnIdx %u; back to the key of 2 batches before %u",
                                    gs.keyDiff[0], gs.keyDiff[1], gs.keyDiff[2], gs.keyDiff[3], gs.keyDiff[4], gs.keyDiff[5], gs.keyDiff[6],
                                    gs.keyDiff[7], gs.keyDiff[8], gs.keyDiff[9], gs.keyDiff[10]);
                        if (g_gxKeyDiff)
                            CX_INFO("[perf] xgx key breaks by inputs bit: nrm %u col0 %u col1 %u tex %u %u %u %u %u %u %u %u texidx %u point %u line %u mixed %u",
                                    gs.keyBits[0], gs.keyBits[1], gs.keyBits[2], gs.keyBits[3], gs.keyBits[4], gs.keyBits[5], gs.keyBits[6],
                                    gs.keyBits[7], gs.keyBits[8], gs.keyBits[9], gs.keyBits[10], gs.keyBits[11], gs.keyBits[12],
                                    gs.keyBits[13], gs.keyBits[14]);
                        if (g_gxKeyDiff)
                            CX_INFO("[perf] xgx pixel state breaks by field: shader %u, TEV regs %u, konst %u, alpha ref %u, fog %u, ind mtx %u, "
                                    "textures %u, SU sizes %u, cull %u, z %u, blend %u, format/scissor %u",
                                    gs.pipeDiff[0], gs.pipeDiff[1], gs.pipeDiff[2], gs.pipeDiff[3], gs.pipeDiff[4], gs.pipeDiff[5],
                                    gs.pipeDiff[6], gs.pipeDiff[7], gs.pipeDiff[8], gs.pipeDiff[9], gs.pipeDiff[10], gs.pipeDiff[11]);
                        {
                            XbShaderStats ss;
                            u32 skipped;
                            static u32 pCompiled;
                            static u64 pTicks;
                            xb_gx_shader_stats(gx, &ss, &skipped);
                            s_dbg.shadersWaiting = ss.pending;
                            s_dbg.drawsSkipped = skipped;
                            if (ss.compiled != pCompiled || ss.pending || skipped)
                                CX_INFO("[perf] shaders: %u from the cache, %u compiled (%u failed, %.0f ms each), %u waiting, "
                                        "%u draws skipped", ss.loaded, ss.compiled, ss.failed,
                                        ss.compiled != pCompiled ? (double)(ss.tCompile - pTicks) * 1000.0 / ((double)tbDelta / dt) / (double)(ss.compiled - pCompiled) : 0.0,
                                        ss.pending, skipped);
                            pCompiled = ss.compiled;
                            pTicks = ss.tCompile;
                        }
                    }
                    tb0 = tbNow;
                    emuQpc = 0;
                    prev = *st;
                }
                if (s_sys.jit->helperHist) LogHelperTop(s_sys.jit->helperHist);
                if (sampler) LogSamples();
            }
            if (s_debugPanel) DebugBuild(gameFps, speed, fps, badgeCpu, badgeRamMb);
            lastSecs = secs;
            if (s_sys.jit && s_fmLearnFile && s_sys.jit->fmLearnNew && ((u32)secs % 10) == 0) FmLearnSave(s_sys.jit, gameId);
            lastCycles = s_sys.cpu.cycles;
            lastFrames = s_sys.frames;
        }
        if (leave || (maxSeconds && secs >= maxSeconds)) break;
        if ((s_safeStage == 0 || s_crashTest) && !crashed &&
            SafeTick(secs, s_sys.jit && g_cxWindow && s_sys.bus.ram == g_cxWindow, s_sys.jit != NULL))
        {
            crashed = 1;
            CX_ERROR("[run] exception in the emulator (simulated by crashtest)");
        }
        if (cx_di_disc_count() > 1)
        {
            static int shown = -1;
            int now = cx_di_disc_index();
            if (shown >= 0 && now != shown && s_sys.disc) Osd(T_DISC_INSERTED, now + 1);
            if (s_sys.disc || shown < 0) shown = now;
            if (s_sys.frames < 2) shown = now;
        }
        if (s_safeNote && secs >= 1)
        {
            s_safeNote = 0;
            Osd(T_SAFE_START, 0);
            s_osdLife = 8000;
            s_osdUntil = GetTickCount() + s_osdLife;
        }
        if (s_showFps >= 2)
        {
            char sp[48], res[48], gxInfo[192];
            _snprintf(sp, sizeof(sp) - 1, Tr(T_SPEED_PCT), speed > 0 ? (int)(speed + 0.5) : 0);
            sp[sizeof(sp) - 1] = 0;
            res[0] = 0;
            gxInfo[0] = 0;
            if (s_showFps >= 3)
            {
                u32 vw, vh;
                cx_vi_size(&s_sys, &vw, &vh);
                _snprintf(res, sizeof(res) - 1, "\n%ux%u > 1280x720", vw, vh);
                res[sizeof(res) - 1] = 0;
                if (s_dbg.haveXenos)
                    _snprintf(gxInfo, sizeof(gxInfo) - 1,
                              "\nXenos %u draws / %u DC\nTex %u hit / %u miss (%u fast, %u upd)\nSubmit %.0f%% Bind %.0f%% Decode %.0f%%\nPresent wait %.0f%%",
                              s_dbg.draws, s_dbg.drawCalls, s_dbg.textureHits, s_dbg.textureMisses, s_dbg.textureFastHits,
                              s_dbg.textureUpdates, s_dbg.drawSubmit, s_dbg.textureBind, s_dbg.textureDecode, s_dbg.swap);
                gxInfo[sizeof(gxInfo) - 1] = 0;
            }
            _snprintf(s_fpsText, sizeof(s_fpsText), "%d FPS\n%s\nCPU %d%%\nRAM %d MB%s%s", gameFps > 0 ? (int)(gameFps + 0.5) : 0, sp,
                      badgeCpu < 0 ? 0 : badgeCpu > 100 ? 100 : badgeCpu, badgeRamMb, res, gxInfo);
        }
        else _snprintf(s_fpsText, sizeof(s_fpsText), "%d FPS", gameFps > 0 ? (int)(gameFps + 0.5) : 0);
        s_fpsText[sizeof(s_fpsText) - 1] = 0;
        if (menuRequest)
        {
            int r;
            menuRequest = 0;
            CX_INFO("[menu] opened at frame %llu", (unsigned long long)s_sys.frames);
            RumbleUpdate(1);
            r = GameMenu(dev, gx, split, &cfg, &action);
            CX_INFO("[menu] closed (%d)", r);
            prevButtons = 0xFFFF;
            {
                int u;
                for (u = 0; u < 4; u++)
                {
                    XINPUT_STATE hs;
                    s_padHeldMask[u] = XInputGetState(u, &hs) == ERROR_SUCCESS ? hs.Gamepad.wButtons : 0;
                }
            }
            QueryPerformanceCounter(&tDraw);
            if (r != RG_CONTINUE)
            {
                result = r;
                break;
            }
            continue;
        }
        if (gx && !crashed && tPresent.QuadPart) continue;

        if (split) RtPause(dev);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        UiBegin(dev);
        if (crashed)
        {
            UiPanel(UI_SAFE_X, 240, UI_WIDTH - 2 * UI_SAFE_X, 200, 18);
            UiTextFit(UI_BOLD, 28, UI_WIDTH - 2 * UI_SAFE_X - 60, title, err, sizeof(err));
            UiText(UI_BOLD, 28, UI_SAFE_X + 30, 290, UI_COL_TEXT, err, UI_LEFT);
            UiText(UI_REGULAR, 22, UI_SAFE_X + 30, 340, UI_COL_TEXT2, Tr(s_gameDead ? T_GAME_STOPPED : T_EMU_ERROR), UI_LEFT);
            UiText(UI_REGULAR, 18, UI_SAFE_X + 30, 390, UI_COL_TEXT3, Tr(T_PRESS_BACK_MENU), UI_LEFT);
        }
        else
        {
            char load[64];
            static const char *const dots[4] = { "", ".", "..", "..." };
            _snprintf(load, sizeof(load), "%s%s", Tr(T_LOADING), dots[(int)(secs * 2) & 3]);
            load[sizeof(load) - 1] = 0;
            UiText(UI_REGULAR, 18, UI_WIDTH - UI_SAFE_X, UI_HEIGHT - UI_SAFE_Y - 10, UI_COL_TEXT3, load, UI_RIGHT);
        }
        UiEnd();
        GameOverlay(NULL);
        dev->Present(NULL, NULL, NULL, NULL);
        if (split) RtResume(dev);
    }
    ExitStep("game stopped");
    CX_INFO("[run] stopped at frame %llu", (unsigned long long)s_sys.frames);
    {
        char pic[48];
        if (picCount) _snprintf(pic, sizeof(pic), "first picture after %.1f s, %u pictures", (picTick - runTick0) / 1000.0, picCount);
        else _snprintf(pic, sizeof(pic), "NO PICTURE");
        pic[sizeof(pic) - 1] = 0;
        CX_INFO("[doctor] summary: %.6s, %u s, %s, emulated frame %llu;%s%s%s%s%s%s%s", s_sys.gameId, (u32)((GetTickCount() - runTick0) / 1000),
                pic, (unsigned long long)s_sys.frames, crashed ? (s_gameDead ? " THE GAME CRASHED;" : " EMULATOR ERROR;") : "",
                s_sys.jit ? "" : " interpreter;", s_sys.jit && s_sys.jit->stats.pollCharged ? " hardware polls charged;" : "",
                g_cxYieldIdle == 2 ? " yield idle found;" : "", ramTold ? " XFB from RAM found;" : "",
                g_cxDolphinFlags || g_cxDbPatchCount ? " Dolphin's database used;" : "",
                s_safeLevel == 1 ? " SAFE START (no fastmem);" : s_safeLevel == 2 ? " SAFE START (interpreter);" : "");
    }
    g_xbExitStep = ExitStep;
    ExitStep("stopped");
    if (crashed && !s_gameDead && s_safeStage == 0)
    {
        CX_WARN("[doctor] an emulator error in the first 20 s of %s: counted as a start that failed", s_safeId);
        s_safeStage = -1;
    }
    else SafeEnd();
    RumbleUpdate(1);
    s_padMaps = s_cfg.padMap;
    s_wiiMaps = s_cfg.wiiMap;
    g_cfgAutoExt = 0;
    g_cfgFps30Avail = 0;
    s_wiiExt = s_cfg.wiiExt;
    ExitStep("DSP thread");
    TtStop();
    ExitStep("second CPU");
    Core2Stop(0);
    if (s_sys.jit && s_jitMap) WriteJitMap(s_sys.jit);
    SplitStop(0);
    L2Stop();
    ExitStep("sound worker");
    DtStop();
    ExitStep("render thread");
    if (split) RtStop(dev);
    if (g_cxDffRecOn) cx_dff_rec_end();
    ExitStep("sampler");
    if (sampler)
    {
        s_samplerQuit = 1;
        WaitForSingleObject(sampler, INFINITE);
        CloseHandle(sampler);
    }
    ExitStep("fastmem sites");
    if (s_sys.jit && s_sys.jit->profBlocks && s_jitProfPc)
    {
        u32 k;
        for (k = 0; k < CX_JIT_MAX_INSNS; k++)
            if (s_sys.jit->profInsn[k])
                CX_INFO("[prof] %08X %llu ticks", s_jitProfPc + 4 * k, (unsigned long long)s_sys.jit->profInsn[k]);
    }
    if (s_sys.jit && s_fmLearnFile) FmLearnSave(s_sys.jit, gameId);
    {
        char list[256], *p;
        IniString("game:\\harissacube.ini", "dumpea", list, sizeof(list));
        if (list[0])
            CX_INFO("[dumpea] msr %08X SDR1 %08X SR7 %08X DBAT3 %08X %08X", s_sys.cpu.msr, s_sys.cpu.spr[CX_SPR_SDR1],
                    s_sys.cpu.sr[7], s_sys.cpu.spr[CX_SPR_DBAT0U + 6], s_sys.cpu.spr[CX_SPR_DBAT0U + 7]);
        for (p = list; *p;)
        {
            u32 ea = (u32)strtoul(p, &p, 16) & ~3u, k, phys;
            for (k = 0; k < 64; k++)
            {
                if (cx_gekko_translate(&s_sys.cpu, ea + 4 * k, 1, 0, &phys) || !cx_bus_is_ram(phys))
                    CX_INFO("[dumpea] %08X -", ea + 4 * k);
                else
                    CX_INFO("[dumpea] %08X %08X (phys %08X)", ea + 4 * k, cx_load_be32(s_sys.bus.ram + phys), phys);
            }
            while (*p == ',' || *p == ' ') p++;
        }
    }
    if (g_cxJobTrace)
    {
        ExitStep("job trace");
        cx_jobtrace_report();
        g_cxJobTrace = 0;
    }
    if (g_cxSpanProf)
    {
        ExitStep("span profile");
        cx_spanprof_report();
        g_cxSpanProf = 0;
    }
    if (s_sys.jit) free(s_sys.jit->helperHist);
    if (s_sys.jit) free((void *)s_sys.jit->bcHint);
    HeapCheck("when the game closed", 1);
    if (s_heapBad)
    {
        ExitStep("heap damaged: dashboard");
        LogFlush();
        XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
    }
    ExitStep("renderer");
    if (s_exitHangTest == 1) Sleep(INFINITE);
    xb_gx_free(gx);
    ExitStep("recompiler");
    cx_jit_free(&s_sys);
    ExitStep("system");
    cx_system_free(&s_sys);
    MemLog("after the game");
    ExitStep(result == RG_DASHBOARD ? "game closed" : NULL);
    return result;
}

static char s_autoGame[64];
static int s_jitProf;
static int s_autoCycle;
static char s_autoNext[256];

#define ART_VIEWS 24
struct ArtView
{
    int used;
    char key[64];
    IDirect3DTexture9 *cover;
    IDirect3DTexture9 *glow;
    int coverW, coverH;
    float coverAt;
    u32 lastUse;
};
static ArtView s_views[ART_VIEWS];
static u32 s_viewClock;

static ArtView *ViewFind(const char *key)
{
    int i;
    for (i = 0; i < ART_VIEWS; i++)
        if (s_views[i].used && !strcmp(s_views[i].key, key)) return &s_views[i];
    return NULL;
}

static void ViewFree(IDirect3DDevice9 *dev, ArtView *v)
{
    if (v->cover) UiImageRelease(dev, v->cover);
    if (v->glow) UiImageRelease(dev, v->glow);
    memset(v, 0, sizeof(*v));
}

static void ViewsTake(IDirect3DDevice9 *dev)
{
    ArtResult r;
    while (ArtTake(&r))
    {
        ArtView *v = ViewFind(r.key);
        int i;
        if (v)
            ViewFree(dev, v);
        else
        {
            int best = 0;
            for (i = 0; i < ART_VIEWS; i++)
            {
                if (!s_views[i].used)
                {
                    best = i;
                    break;
                }
                if (s_views[i].lastUse < s_views[best].lastUse) best = i;
            }
            v = &s_views[best];
            if (v->used)
            {
                ArtForget(v->key);
                ViewFree(dev, v);
            }
        }
        v->used = 1;
        strncpy(v->key, r.key, sizeof(v->key) - 1);
        if (r.cover)
        {
            v->cover = UiImageCreate(dev, r.cover, r.w, r.h);
            v->coverW = r.w;
            v->coverH = r.h;
            if (r.glow) v->glow = UiImageCreate(dev, r.glow, ART_GLOW_W, ART_GLOW_H);
        }
        v->coverAt = UiTime();
        v->lastUse = ++s_viewClock;
        ArtResultFree(&r);
    }
}

static void ViewsClear(IDirect3DDevice9 *dev)
{
    int i;
    for (i = 0; i < ART_VIEWS; i++)
        if (s_views[i].used) ViewFree(dev, &s_views[i]);
    ArtForgetAll();
}

static void ArtGameOf(const GameEntry *g, ArtGame *a)
{
    memset(a, 0, sizeof(*a));
    strncpy(a->key, g->file, sizeof(a->key) - 1);
    if (!g->zip && g->format >= 0 && strlen(g->id) == 6) strcpy(a->id, g->id);
}

static void ArtWantAround(const std::vector<GameEntry> &games, int sel)
{
    ArtGame want[9];
    int n = (int)games.size(), c = 0, d, s, i, idx[9];
    if (!n) return;
    idx[c] = sel;
    ArtGameOf(&games[sel], &want[c++]);
    for (d = 1; d <= 4; d++)
        for (s = 1; s >= -1; s -= 2)
        {
            int k = (((sel + s * d) % n) + n) % n, dup = 0;
            for (i = 0; i < c; i++) dup |= idx[i] == k;
            if (dup) continue;
            idx[c] = k;
            ArtGameOf(&games[k], &want[c++]);
        }
    ArtWant(want, c);
}

static void ArtAll(const std::vector<GameEntry> &games)
{
    std::vector<ArtGame> all;
    size_t i;
    for (i = 0; i < games.size(); i++)
    {
        ArtGame a;
        ArtGameOf(&games[i], &a);
        if (a.id[0]) all.push_back(a);
    }
    if (!all.empty()) ArtBulkStart(&all[0], (int)all.size());
}

static void CoverDraw(const GameEntry *g, float x, float y, float w, float h, int busy)
{
    ArtView *v = ViewFind(g->file);
    if (v) v->lastUse = ++s_viewClock;
    if (v && v->cover)
    {
        float a = (UiTime() - v->coverAt) / 0.25f, cw = (float)v->coverW, ch = (float)v->coverH, k, dx, dy;
        if (a > 1) a = 1;
        k = w / cw < h / ch ? w / cw : h / ch;
        cw *= k;
        ch *= k;
        dx = x + (w - cw) * 0.5f;
        dy = y + (h - ch) * 0.5f;
        if (v->glow) UiImage(v->glow, dx - 20, dy - 20, cw + 40, ch + 40, 32, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), a * 0.45f));
        UiShadow(dx, dy + 4, cw, ch, 6, 14, UiAlpha(D3DCOLOR_ARGB(150, 0, 0, 0), a));
        UiImage(v->cover, dx, dy, cw, ch, 6, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), a));
        return;
    }
    UiRoundRect(x, y, w, h, 10, D3DCOLOR_ARGB(70, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
    UiRoundRing(x, y, w, h, 10, 1.0f, UI_COL_LINE);
    UiText(UI_BOLD, 26, x + w * 0.5f, y + h * 0.5f, UI_COL_TEXT3, g->id[0] && !g->zip ? g->id : "?", UI_CENTER);
    if (busy) UiText(UI_REGULAR, 16, x + w * 0.5f, y + h * 0.5f + 34, UI_COL_TEXT2, Tr(T_DOWNLOADING), UI_CENTER);
}

static const char *RegionName(char c)
{
    switch (c)
    {
    case 'E': return "USA";
    case 'J': return "JPN";
    case 'K': return "KOR";
    case 'P': case 'X': case 'Y': return "EUR";
    case 'D': return "GER";
    case 'F': return "FRA";
    case 'S': return "ESP";
    case 'I': return "ITA";
    case 'U': return "AUS";
    default: return "?";
    }
}

static void FlowCover(const GameEntry *g, float cx, float floorY, float h, float al, int selected, int busy)
{
    ArtView *v = ViewFind(g->file);
    float w = h * (160.0f / 224.0f), x, y, fade = 1.0f, rh;
    D3DCOLOR white = UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), al), dim;
    if (v) v->lastUse = ++s_viewClock;
    if (v && v->cover && v->coverW && v->coverH) w = h * (float)v->coverW / (float)v->coverH;
    x = cx - w * 0.5f;
    y = floorY - h;
    rh = h * 0.12f;
    if (v && v->cover)
    {
        fade = (UiTime() - v->coverAt) / 0.25f;
        if (fade > 1) fade = 1;
        if (selected && v->glow)
        {
            int q;
            for (q = 0; q < 7; q++)
            {
                float m = 10.0f + q * 11.0f;
                UiImage(v->glow, x - m, y - m, w + 2 * m, h + m * 0.6f, 20.0f + q * 9.0f,
                        UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), al * fade * 0.085f));
            }
        }
        UiShadow(x, y + 8, w, h, 8, selected ? 26.0f : 16.0f, UiAlpha(D3DCOLOR_ARGB(170, 0, 0, 0), al * fade));
        dim = selected ? white : UiAlpha(D3DCOLOR_ARGB(255, 205, 208, 220), al);
        UiImage(v->cover, x, y, w, h, 8, UiAlpha(dim, fade));
        UiImageEx(v->cover, x, floorY + 5, w, rh, 6, UiAlpha(D3DCOLOR_ARGB(80, 255, 255, 255), al * fade),
                  D3DCOLOR_ARGB(0, 255, 255, 255), 1);
        if (selected) UiRoundRing(x, y, w, h, 8, 1.5f, UiAlpha(D3DCOLOR_ARGB(110, 255, 255, 255), al * fade));
        return;
    }
    UiShadow(x, y + 8, w, h, 10, 16, UiAlpha(D3DCOLOR_ARGB(150, 0, 0, 0), al));
    UiRoundRect(x, floorY + 5, w, rh, 8, UiAlpha(D3DCOLOR_ARGB(26, 255, 255, 255), al), D3DCOLOR_ARGB(0, 255, 255, 255));
    UiRoundRect(x, y, w, h, 10, UiAlpha(D3DCOLOR_ARGB(255, 44, 46, 60), al), UiAlpha(D3DCOLOR_ARGB(255, 30, 31, 41), al));
    UiRoundRing(x, y, w, h, 10, 1.0f, UiAlpha(UI_COL_LINE, al));
    UiText(UI_BOLD, h * 0.09f, cx, y + h * 0.5f, UiAlpha(UI_COL_TEXT3, al), g->id[0] && !g->zip ? g->id : "?", UI_CENTER);
    if (busy) UiText(UI_REGULAR, 15, cx, y + h * 0.5f + 30, UiAlpha(UI_COL_TEXT2, al), Tr(T_DOWNLOADING), UI_CENTER);
}

static void FilterGames(const std::vector<GameEntry> &all, std::vector<GameEntry> &view, int filter)
{
    size_t i;
    view.clear();
    for (i = 0; i < all.size(); i++)
        if (!filter || all[i].plat == filter) view.push_back(all[i]);
}

static int CountGames(const std::vector<GameEntry> &all, int filter)
{
    size_t i;
    int n = 0;
    for (i = 0; i < all.size(); i++)
        if (!filter || all[i].plat == filter) n++;
    return n;
}

static int FindGame(const std::vector<GameEntry> &games, const char *file, int def)
{
    size_t i;
    for (i = 0; i < games.size(); i++)
        if (!strcmp(games[i].file, file)) return (int)i;
    return def;
}

static void FilterBar(const std::vector<GameEntry> &all, int filter, float cy)
{
    const char *names[3];
    char seg[3][48];
    float w[3], total = 0, x, lb;
    const float pad = 18, h = 32;
    int k;
    names[0] = Tr(T_LIST_ALL);
    names[1] = "GameCube";
    names[2] = "Wii";
    for (k = 0; k < 3; k++)
    {
        _snprintf(seg[k], sizeof(seg[k]) - 1, "%s  %d", names[k], CountGames(all, k));
        seg[k][sizeof(seg[k]) - 1] = 0;
        w[k] = UiTextWidth(UI_BOLD, 16, seg[k]) + pad * 2;
        total += w[k];
    }
    lb = UiFooterWidth("LB");
    x = UI_WIDTH * 0.5f - (total + lb + 12) * 0.5f;
    UiFooter(x, cy, "LB");
    x += lb + 12;
    UiRoundRect(x, cy - h * 0.5f, total, h, h * 0.5f, D3DCOLOR_ARGB(150, 20, 21, 28), D3DCOLOR_ARGB(150, 14, 15, 20));
    UiRoundRing(x, cy - h * 0.5f, total, h, h * 0.5f, 1.0f, UI_COL_LINE);
    for (k = 0; k < 3; k++)
    {
        if (k == filter)
        {
            UiRoundRect(x + 2, cy - h * 0.5f + 2, w[k] - 4, h - 4, (h - 4) * 0.5f, UI_COL_ACCENT_HI, UI_COL_ACCENT);
            UiText(UI_BOLD, 16, x + w[k] * 0.5f, cy, UI_COL_TEXT, seg[k], UI_CENTER);
        }
        else
            UiText(UI_BOLD, 16, x + w[k] * 0.5f, cy, UI_COL_TEXT3, seg[k], UI_CENTER);
        x += w[k];
    }
}

#define LV_X ((float)UI_SAFE_X)
#define LV_Y 128.0f
#define LV_W 556.0f
#define LV_ROW_H 36.0f
#define LV_PAD 12.0f
#define LV_CARD_X 644.0f
#define LV_CARD_W ((float)UI_WIDTH - UI_SAFE_X - LV_CARD_X)
#define LV_STAGE_H 262.0f

static float LvSmooth(float t)
{
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    return t * t * (3.0f - 2.0f * t);
}

static void ListTag(const GameEntry *g, int filter, char *out, size_t size)
{
    char discs[32];
    out[0] = 0;
    if (GameZipped(g)) strcat(out, "ZIP");
    if (g->discs > 1)
    {
        _snprintf(discs, sizeof(discs) - 1, Tr(T_DISCS), g->discs);
        discs[sizeof(discs) - 1] = 0;
        if (out[0]) strcat(out, "  " UI_CH_MIDDOT "  ");
        strncat(out, discs, size - strlen(out) - 1);
    }
    if (!filter && g->plat)
    {
        if (out[0]) strncat(out, "  " UI_CH_MIDDOT "  ", size - strlen(out) - 1);
        strncat(out, g->plat == GAME_WII ? "Wii" : "GC", size - strlen(out) - 1);
    }
}

static void ListCard(const GameEntry *g, int sel, int n, int busy, float selAt, float h)
{
    const float x = LV_CARD_X, y = LV_Y, w = LV_CARD_W, ix = x + 22, iw = w - 44;
    const float sx = ix, sy = y + 20, sw = iw, sh = LV_STAGE_H;
    ArtView *v = ViewFind(g->file);
    float now = UiTime(), k0 = LvSmooth((now - selAt) / 0.2f), a = 0.3f + 0.7f * k0, slide = (1.0f - k0) * 10.0f, ca = 0, ty, tx;
    char buf[256], chip[6][64];
    int nc = 0, k, lines;
    UiPanel(x, y, w, h, 20);
    if (v) v->lastUse = ++s_viewClock;
    if (v && v->cover) ca = LvSmooth((now - (v->coverAt > selAt ? v->coverAt : selAt)) / 0.25f);
    UiRoundRect(sx, sy, sw, sh, 16, D3DCOLOR_ARGB(255, 22, 23, 31), D3DCOLOR_ARGB(255, 16, 17, 23));
    if (ca < 1)
        UiText(UI_BOLD, 34, sx + sw * 0.5f, sy + sh * 0.5f, UiAlpha(UI_COL_TEXT3, a * (1.0f - ca)), g->id[0] && !g->zip ? g->id : "?",
               UI_CENTER);
    if (ca > 0)
    {
        float maxW = sw - 56, maxH = sh - 36, cw = (float)v->coverW, ch = (float)v->coverH, kk, cx, cy;
        if (v->glow) UiImage(v->glow, sx, sy, sw, sh, 16, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), ca * a));
        UiRoundRect(sx, sy, sw, sh, 16, UiAlpha(D3DCOLOR_ARGB(120, 12, 13, 18), ca * a), UiAlpha(D3DCOLOR_ARGB(185, 12, 13, 18), ca * a));
        kk = maxW / cw < maxH / ch ? maxW / cw : maxH / ch;
        if (kk > 1.15f) kk = 1.15f;
        cw *= kk;
        ch *= kk;
        cx = sx + (sw - cw) * 0.5f;
        cy = sy + (sh - ch) * 0.5f + (1.0f - ca) * 6.0f;
        UiShadow(cx, cy + 8, cw, ch, 8, 26, UiAlpha(D3DCOLOR_ARGB(170, 0, 0, 0), ca * a));
        UiImage(v->cover, cx, cy, cw, ch, 7, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), ca * a));
        UiRoundRing(cx, cy, cw, ch, 7, 1.0f, UiAlpha(D3DCOLOR_ARGB(40, 255, 255, 255), ca * a));
    }
    UiRoundRing(sx, sy, sw, sh, 16, 1.0f, UiAlpha(UI_COL_LINE, a));
    if (busy && ca <= 0)
    {
        float pw = UiTextWidth(UI_REGULAR, 15, Tr(T_DOWNLOADING)) + 64, ph = 30, px = sx + sw - pw - 12, py = sy + sh - ph - 12;
        int d;
        UiRoundRect(px, py, pw, ph, ph * 0.5f, D3DCOLOR_ARGB(200, 16, 17, 23), D3DCOLOR_ARGB(200, 16, 17, 23));
        UiText(UI_REGULAR, 15, px + 14, py + ph * 0.5f, UI_COL_TEXT2, Tr(T_DOWNLOADING), UI_LEFT);
        for (d = 0; d < 3; d++)
        {
            float on = 0.5f + 0.5f * sinf(now * 6.0f - d * 0.9f);
            UiCircle(px + pw - 38 + d * 11, py + ph * 0.5f, 3.0f, UiAlpha(UI_COL_ACCENT_HI, 0.35f + 0.65f * on));
        }
    }

    ty = sy + sh + 34 + slide;
    tx = ix;
    if (g->fav)
    {
        UiCircle(ix + 5, ty, 5.0f, UiAlpha(D3DCOLOR_ARGB(255, 252, 206, 66), a));
        tx += 20;
    }
    lines = UiTextWrap(UI_BOLD, 26, iw - (tx - ix), 2, GameName(g), buf, sizeof(buf));
    UiText(UI_BOLD, 26, tx, ty, UiAlpha(UI_COL_TEXT, a), buf, UI_LEFT);
    ty += (lines - 1) * 26 * 1.35f + 42;

    if (g->id[0] && !g->zip) _snprintf(chip[nc++], 63, "%s", g->id);
    if (g->id[0] && !g->zip) _snprintf(chip[nc++], 63, "%s", RegionName(g->id[3]));
    if (g->discs > 1) _snprintf(chip[nc++], 63, Tr(T_DISCS), g->discs);
    _snprintf(chip[nc++], 63, "%d MB", (int)g->sizeMb);
    _snprintf(chip[nc++], 63, "%s", g->zip ? "ZIP" : g->format >= 0 ? cx_disc_format_name(g->format) : "?");
    _snprintf(chip[nc++], 63, "%d / %d", sel + 1, n);
    tx = ix;
    for (k = 0; k < nc; k++)
    {
        float cw;
        int last = k == nc - 1;
        D3DCOLOR fill = k == 0 ? UiAlpha(UI_COL_ACCENT, 0.35f * a) : last ? D3DCOLOR_ARGB(0, 0, 0, 0) : UiAlpha(D3DCOLOR_ARGB(38, 255, 255, 255), a);
        chip[k][63] = 0;
        cw = UiTextWidth(UI_BOLD, 14, chip[k]) + 22;
        if (tx + cw > ix + iw) break;
        UiRoundRect(tx, ty - 12, cw, 24, 12, fill, fill);
        UiRoundRing(tx, ty - 12, cw, 24, 12, 1.0f, k == 0 ? UiAlpha(UI_COL_ACCENT_HI, 0.8f * a) : UiAlpha(UI_COL_LINE, a));
        UiText(UI_BOLD, 14, tx + cw * 0.5f, ty, UiAlpha(k == 0 ? UI_COL_TEXT : last ? UI_COL_TEXT3 : UI_COL_TEXT2, a), chip[k], UI_CENTER);
        tx += cw + 8;
    }
    ty += 34;
    UiTextFit(UI_REGULAR, 15, iw, g->file, buf, sizeof(buf));
    UiText(UI_REGULAR, 15, ix, ty, UiAlpha(UI_COL_TEXT3, a), buf, UI_LEFT);
}

static void ListViewDraw(const std::vector<GameEntry> &games, int sel, int top, int rows, int filter, const char *artBusy, float selAt,
                         float *selY, float *selYAt)
{
    const float listH = rows * LV_ROW_H + 2 * LV_PAD;
    int n = (int)games.size(), i;
    float target = LV_Y + LV_PAD + (sel - top) * LV_ROW_H, now = UiTime(), dt = now - *selYAt, textR;
    char buf[160], tag[96];
    *selYAt = now;
    if (dt < 0 || dt > 0.3f || *selY < LV_Y)
        *selY = target;
    else
    {
        float kk = dt * 16.0f;
        *selY += (target - *selY) * (kk > 1.0f ? 1.0f : kk);
        if (fabsf(target - *selY) < 0.25f) *selY = target;
    }
    UiPanel(LV_X, LV_Y, LV_W, listH, 20);
    {
        float bx = LV_X + 10, bw = LV_W - (n > rows ? 36 : 20), by = *selY + 1, bh = LV_ROW_H - 2;
        UiRoundRect(bx, by, bw, bh, 12, D3DCOLOR_ARGB(78, 28, 196, 214), D3DCOLOR_ARGB(54, 28, 196, 214));
        UiRoundRing(bx, by, bw, bh, 12, 1.0f, D3DCOLOR_ARGB(60, 104, 232, 240));
        UiRoundRect(bx + 7, by + bh * 0.25f, 4, bh * 0.5f, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    }
    textR = LV_X + LV_W - (n > rows ? 40 : 26);
    for (i = 0; i < rows && top + i < n; i++)
    {
        const GameEntry *g = &games[top + i];
        float cy = LV_Y + LV_PAD + i * LV_ROW_H + LV_ROW_H * 0.5f, tagW = 0, textW;
        int s = top + i == sel, font = s ? UI_BOLD : UI_REGULAR;
        ListTag(g, filter, tag, sizeof(tag));
        if (tag[0])
        {
            tagW = UiTextWidth(UI_REGULAR, 15, tag) + 14;
            UiText(UI_REGULAR, 15, textR, cy, s ? UI_COL_TEXT2 : UI_COL_TEXT3, tag, UI_RIGHT);
        }
        textW = textR - tagW - (LV_X + 30) - (g->fav ? 22 : 0);
        UiTextFit(font, 21, textW, GameName(g), buf, sizeof(buf));
        UiText(font, 21, LV_X + 30, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, buf, UI_LEFT);
        if (g->fav)
            UiCircle(LV_X + 30 + UiTextWidth(font, 21, buf) + 12, cy, 4.0f, D3DCOLOR_ARGB(255, 252, 206, 66));
    }
    if (n > rows)
    {
        float tx = LV_X + LV_W - 16, ty = LV_Y + LV_PAD + 4, th = listH - 2 * LV_PAD - 8, hh = th * rows / n, yy;
        if (hh < 28) hh = 28;
        yy = ty + (th - hh) * top / (float)(n - rows);
        UiRoundRect(tx, ty, 4, th, 2, D3DCOLOR_ARGB(20, 255, 255, 255), D3DCOLOR_ARGB(20, 255, 255, 255));
        UiRoundRect(tx, yy, 4, hh, 2, D3DCOLOR_ARGB(150, 255, 255, 255), D3DCOLOR_ARGB(110, 255, 255, 255));
    }
    ListCard(&games[sel], sel, n, !strcmp(artBusy, games[sel].file), selAt, listH);
}

static void GameBrowser(IDirect3DDevice9 *dev, const char *status, int discCrc, int autoCheck, int autoRun)
{
    std::vector<GameEntry> all, games;
    UiInput in;
    int sel = 0, top = 0;
    int filter = (autoRun || autoCheck) ? 0 : s_cfg.listFilter;
    DWORD toastAt = 0;
    const char *toast = NULL;
    const int rows = 12;
    int bootNow = 0;
    char jumpLetter = 0;
    float jumpAt = 0;
    float flowPos = 0, flowAt = UiTime();
    float selAt = UiTime(), selY = 0, selYAt = 0;
    int lastSel = -1;
    DWORD toastLife = 2500;
    static char note[192];
    StartMark("games list: start");
    ListGames(all);
    StartMark("games list: games read");
    if (filter && !CountGames(all, filter)) filter = 0;
    FilterGames(all, games, filter);
    ArtStart(s_logDrive);
    ArtSetNetwork(s_cfg.artDownload);
    ArtPause(0);
    UiInputInit(&in);
    StartMark("games list: box art started");
    if (g_settingsTest)
    {
        SettingsScreen(dev, &s_cfg, s_settingsPath);
        g_settingsTest = 0;
    }
    if ((autoRun || autoCheck) && s_autoGame[0])
    {
        size_t k, len = strlen(s_autoGame);
        for (k = 0; k < games.size(); k++)
            if (!_strnicmp(games[k].file, s_autoGame, len))
            {
                sel = (int)k;
                break;
            }
    }
    for (;;)
    {
        WORD down = UiInputPoll(&in);
        int n = (int)games.size(), i;
        char buf[160];
        if ((down & XINPUT_GAMEPAD_BACK) && ConfirmQuit(dev)) return;
        if (down & XINPUT_GAMEPAD_BACK) UiInputInit(&in);
        {
            int na, nb, id = ArtTakeNote(&na, &nb);
            if (id >= 0)
            {
                _snprintf(note, sizeof(note) - 1, Tr(id), na, nb);
                note[sizeof(note) - 1] = 0;
                toast = note;
                toastAt = GetTickCount();
                toastLife = 6000;
            }
        }
        if (down & XINPUT_GAMEPAD_Y)
        {
            SettingsScreen(dev, &s_cfg, s_settingsPath);
            ApplyConfig(&s_cfg);
            ArtSetNetwork(s_cfg.artDownload);
            UiInputInit(&in);
        }
        if (g_artAllAsked)
        {
            g_artAllAsked = 0;
            ArtAll(all);
            toast = Tr(T_GETTING_ART);
            toastAt = GetTickCount();
            toastLife = 4000;
            continue;
        }
        if (down & XINPUT_GAMEPAD_Y) continue;
        if (down & XINPUT_GAMEPAD_X)
        {
            AboutScreen(dev);
            UiInputInit(&in);
            continue;
        }
        if ((down & XINPUT_GAMEPAD_LEFT_SHOULDER) && !all.empty())
        {
            char file[64];
            file[0] = 0;
            if (n) strcpy(file, games[sel].file);
            filter = (filter + 1) % 3;
            FilterGames(all, games, filter);
            n = (int)games.size();
            sel = n ? FindGame(games, file, 0) : 0;
            top = 0;
            flowPos = (float)sel;
            s_cfg.listFilter = filter;
            if (s_settingsPath[0] && !ConfigWriteKey(s_settingsPath, "list", ConfigListName(filter)))
                CX_WARN("[browser] cannot write %s", s_settingsPath);
            CX_INFO("[browser] LB: filter %s, %d games", ConfigListName(filter), n);
        }
        if (n && s_cfg.listView)
        {
            if (down & XINPUT_GAMEPAD_DPAD_DOWN) sel = (sel + 1) % n;
            if (down & XINPUT_GAMEPAD_DPAD_UP) sel = (sel + n - 1) % n;
            if (down & XINPUT_GAMEPAD_DPAD_RIGHT)
            {
                sel = sel + rows < n ? sel + rows : n - 1;
                top += rows;
                if (top > n - rows) top = n - rows;
                if (top < 0) top = 0;
            }
            if (down & XINPUT_GAMEPAD_DPAD_LEFT)
            {
                sel = sel > rows ? sel - rows : 0;
                top -= rows;
                if (top < 0) top = 0;
            }
        }
        else if (n)
        {
            if (down & (XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT)) sel = (sel + 1) % n;
            if (down & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT)) sel = (sel + n - 1) % n;
        }
        if (n)
        {
            if (down & (UI_BTN_LT | UI_BTN_RT))
            {
                sel = LetterJump(games, sel, (down & UI_BTN_RT) ? 1 : -1);
                jumpLetter = GameLetter(&games[sel]);
                jumpAt = UiTime();
            }
            if (down & XINPUT_GAMEPAD_B)
            {
                char file[64];
                size_t k;
                strcpy(file, games[sel].file);
                games[sel].fav = !games[sel].fav;
                for (k = 0; k < all.size(); k++)
                    if (!strcmp(all[k].file, file)) all[k].fav = games[sel].fav;
                FavSave(all);
                std::sort(all.begin(), all.end(), GameLess);
                std::sort(games.begin(), games.end(), GameLess);
                for (k = 0; k < games.size(); k++)
                    if (!strcmp(games[k].file, file)) sel = (int)k;
                toast = Tr(games[sel].fav ? T_FAV_ADDED : T_FAV_REMOVED);
                toastAt = GetTickCount();
                toastLife = 2500;
                CX_INFO("[browser] B: %s %s", games[sel].file, games[sel].fav ? "favourite" : "no longer favourite");
            }
            if (((down & XINPUT_GAMEPAD_A) || autoRun) && GameZipped(&games[sel]))
            {
                GameEntry g = games[sel];
                int k, failed = 0;
                if (g.discs > 1)
                {
                    for (k = 0; k < g.discs && !failed; k++)
                    {
                        char t[96], dn[32];
                        if (!g.part[k].zip) continue;
                        _snprintf(dn, sizeof(dn), Tr(T_DISC_N), k + 1);
                        dn[sizeof(dn) - 1] = 0;
                        _snprintf(t, sizeof(t), "%s - %s", GameName(&g), dn);
                        t[sizeof(t) - 1] = 0;
                        failed = ExtractZipGame(dev, g.part[k].file, g.part[k].inner, t) != 0;
                    }
                    strcpy(g.inner, g.part[0].zip ? g.part[0].inner : g.part[0].file);
                }
                else
                    failed = ExtractZipGame(dev, g.file, g.inner, g.title) != 0;
                if (failed)
                {
                    toast = Tr(T_UNZIP_FAILED);
                    toastAt = GetTickCount();
                    toastLife = 2500;
                    autoRun = 0;
                }
                else
                {
                    ListGames(all);
                    FilterGames(all, games, filter);
                    for (k = 0; k < (int)games.size(); k++)
                        if (!strcmp(games[k].file, g.inner)) sel = k;
                    if (sel >= (int)games.size()) sel = 0;
                    bootNow = 1;
                    continue;
                }
                UiInputInit(&in);
            }
            else if (((down & XINPUT_GAMEPAD_A) || autoRun || bootNow) && games[sel].format >= 0)
            {
                bootNow = 0;
                char path[128];
                int k;
                _snprintf(path, sizeof(path), "game:\\games\\%s", games[sel].file);
                path[sizeof(path) - 1] = 0;
                CX_INFO("[browser] A on %s", games[sel].file);
                s_discCount = games[sel].discs > 1 ? games[sel].discs : 0;
                for (k = 0; k < s_discCount; k++)
                {
                    _snprintf(s_discPaths[k], sizeof(s_discPaths[k]), "game:\\games\\%s", games[sel].part[k].file);
                    s_discPaths[k][sizeof(s_discPaths[k]) - 1] = 0;
                }
                ArtPause(1);
                ViewsClear(dev);
                for (;;)
                {
                    int r = RunGame(dev, path, games[sel].title[0] ? games[sel].title : games[sel].file, games[sel].id, autoRun,
                                    s_jitProf);
                    g_menuWiiGame = 0;
                    if (r == RG_RESET) continue;
                    if (r == RG_DASHBOARD) return;
                    break;
                }
                s_discCount = 0;
                if (s_runNote >= 0)
                {
                    toast = Tr(s_runNote);
                    toastAt = GetTickCount();
                    toastLife = 8000;
                    s_runNote = -1;
                }
                ApplyConfig(&s_cfg);
                ArtSetNetwork(s_cfg.artDownload);
                ArtPause(0);
                UiInputInit(&in);
                if (autoRun && s_autoCycle > 0)
                {
                    int k;
                    s_autoCycle--;
                    for (k = 1; k <= n; k++)
                        if (!games[(sel + k) % n].zip && games[(sel + k) % n].format >= 0) break;
                    sel = (sel + k) % n;
                    if (s_autoNext[0])
                    {
                        static const char *at = s_autoNext;
                        size_t len = strcspn(at, "|"), g;
                        for (g = 0; len && g < games.size(); g++)
                            if (!_strnicmp(games[g].file, at, len))
                            {
                                sel = (int)g;
                                break;
                            }
                        at += len;
                        if (*at == '|') at++;
                    }
                    CX_INFO("[browser] autocycle: next %s (%d left)", games[sel].file, s_autoCycle);
                    continue;
                }
                autoRun = 0;
            }
            else if ((down & XINPUT_GAMEPAD_RIGHT_SHOULDER) || autoCheck)
            {
                static char msg[160];
                char path[128];
                _snprintf(path, sizeof(path), "game:\\games\\%s", games[sel].file);
                path[sizeof(path) - 1] = 0;
                CX_INFO("[browser] RB (disc check) on %s", games[sel].file);
                DiscCheck(path, discCrc, msg, sizeof(msg));
                toast = msg;
                toastAt = GetTickCount();
                toastLife = 2500;
                autoCheck = 0;
            }
        }
        if (sel < top) top = sel;
        if (sel >= top + rows) top = sel - rows + 1;
        if (top > n - rows) top = n > rows ? n - rows : 0;
        if (sel != lastSel)
        {
            lastSel = sel;
            selAt = UiTime();
        }
        if (n)
        {
            ArtWantAround(games, sel);
            ViewsTake(dev);
        }

        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        UiBackdrop();
        UiBrand(UI_SAFE_X, 72, 34);
        UiText(UI_REGULAR, 18, UI_WIDTH - UI_SAFE_X, 72, UI_COL_TEXT3, "v" CX_VERSION_STRING, UI_RIGHT);
        {
            ArtStatus fst;
            const char *artBusy;
            ArtGetStatus(&fst);
            artBusy = fst.busyKey;
            if (s_cfg.listView && n) ListViewDraw(games, sel, top, rows, filter, artBusy, selAt, &selY, &selYAt);
        if (!s_cfg.listView)
        {
            const float cx = UI_WIDTH * 0.5f, floorY = 480.0f, mainH = 372.0f;
            float now = UiTime(), dt = now - flowAt, d;
            int k, order[9], no = 0;
            flowAt = now;
            if (dt > 0.1f) dt = 0.1f;
            if (n)
            {
                d = (float)sel - flowPos;
                if (d > n * 0.5f) flowPos += (float)n;
                if (d < -n * 0.5f) flowPos -= (float)n;
                d = (float)sel - flowPos;
                flowPos += d * (dt * 11.0f > 1.0f ? 1.0f : dt * 11.0f);
                if (d < 0.002f && d > -0.002f) flowPos = (float)sel;
            }
            {
                int q;
                for (q = 0; q < 12; q++)
                {
                    float f = 1.0f - (float)q / 12.0f;
                    UiRect(cx - 35.0f * (q + 1), floorY + 2, 35, 1, UiAlpha(D3DCOLOR_ARGB(60, 255, 255, 255), f));
                    UiRect(cx + 35.0f * q, floorY + 2, 35, 1, UiAlpha(D3DCOLOR_ARGB(60, 255, 255, 255), f));
                }
            }
            for (k = 4; k >= 1; k--)
            {
                order[no++] = -k;
                order[no++] = k;
            }
            order[no++] = 0;
            for (k = 0; k < no && n; k++)
            {
                int slot = (int)(flowPos + (flowPos >= 0 ? 0.5f : -0.5f)) + order[k];
                float dist, ad, sx, sc, al, h;
                const GameEntry *g;
                if (n < 2 && order[k]) continue;
                if (n < 9 && (order[k] > n / 2 || -order[k] > (n - 1) / 2)) continue;
                g = &games[((slot % n) + n) % n];
                dist = (float)slot - flowPos;
                ad = dist < 0 ? -dist : dist;
                if (ad > 4.2f) continue;
                sx = ad <= 1.0f ? ad * 262.0f : 262.0f + (ad - 1.0f) * 160.0f;
                sx = cx + (dist < 0 ? -sx : sx);
                sc = 1.0f - 0.30f * (ad < 1.0f ? ad : 1.0f) - 0.12f * (ad > 1.0f ? ad - 1.0f : 0.0f);
                al = 1.0f - 0.40f * (ad < 1.0f ? ad : 1.0f) - 0.18f * (ad > 1.0f ? ad - 1.0f : 0.0f);
                if (ad > 3.2f) al *= (4.2f - ad);
                h = mainH * sc;
                FlowCover(g, sx, floorY, h, al, ad < 0.5f, ad < 0.5f && !strcmp(artBusy, g->file));
            }
        }
        }
        if (!n)
            UiText(UI_REGULAR, 24, UI_WIDTH * 0.5f, 300, UI_COL_TEXT2,
                   Tr(all.empty() ? T_NO_GAMES : filter == 1 ? T_LIST_NO_GC : T_LIST_NO_WII), UI_CENTER);
        if (!all.empty()) FilterBar(all, filter, 72);
        if (jumpLetter)
        {
            float age = UiTime() - jumpAt, al = age < 0.45f ? 1.0f : 1.0f - (age - 0.45f) / 0.25f;
            if (al > 0)
            {
                char l[2] = { jumpLetter, 0 };
                float bx = UI_WIDTH * 0.5f - 64, by = 272 - 64;
                if (s_cfg.listView)
                {
                    bx = LV_X + LV_W * 0.5f - 64;
                    by = LV_Y + (rows * LV_ROW_H + 2 * LV_PAD) * 0.5f - 64;
                }
                UiRoundRect(bx, by, 128, 128, 28, UiAlpha(D3DCOLOR_ARGB(230, 30, 32, 42), al), UiAlpha(D3DCOLOR_ARGB(230, 20, 21, 28), al));
                UiRoundRing(bx, by, 128, 128, 28, 1.0f, UiAlpha(UI_COL_LINE, al));
                UiText(UI_BOLD, 76, bx + 64, by + 64, UiAlpha(UI_COL_TEXT, al), l, UI_CENTER);
            }
            else jumpLetter = 0;
        }
        if (n && s_cfg.listView)
        {
            ArtStatus st;
            char line[160];
            ArtGetStatus(&st);
            if (st.bulk)
            {
                if (st.done) _snprintf(line, sizeof(line), Tr(T_ART_PROGRESS), st.done, st.total);
                else _snprintf(line, sizeof(line), "%s", Tr(T_ART_CONNECTING));
                line[sizeof(line) - 1] = 0;
                UiTextFit(UI_REGULAR, 14, 300, line, buf, sizeof(buf));
                UiText(UI_REGULAR, 14, UI_SAFE_X, 614, UI_COL_TEXT2, buf, UI_LEFT);
            }
        }
        else if (n)
        {
            const GameEntry *g = &games[sel];
            char chip[6][64], line[160];
            int nc = 0, k;
            float tw = 0, x, y = 548;
            ArtStatus st;
            ArtGetStatus(&st);
            UiTextFit(UI_BOLD, 26, 900, GameName(g), buf, sizeof(buf));
            {
                float w = UiTextWidth(UI_BOLD, 26, buf);
                UiText(UI_BOLD, 26, UI_WIDTH * 0.5f, y, UI_COL_TEXT, buf, UI_CENTER);
                if (g->fav) UiCircle(UI_WIDTH * 0.5f - w * 0.5f - 16, y, 5.0f, D3DCOLOR_ARGB(255, 252, 206, 66));
            }
            if (g->id[0] && !g->zip) _snprintf(chip[nc++], 63, "%s", g->id);
            if (g->id[0] && !g->zip) _snprintf(chip[nc++], 63, "%s", RegionName(g->id[3]));
            if (g->discs > 1) _snprintf(chip[nc++], 63, Tr(T_DISCS), g->discs);
            _snprintf(chip[nc++], 63, "%d MB", (int)g->sizeMb);
            _snprintf(chip[nc++], 63, "%s", g->zip ? "ZIP" : g->format >= 0 ? cx_disc_format_name(g->format) : "?");
            _snprintf(chip[nc++], 63, "%d / %d", sel + 1, n);
            for (k = 0; k < nc; k++)
            {
                chip[k][63] = 0;
                tw += UiTextWidth(UI_BOLD, 14, chip[k]) + 22 + (k ? 8 : 0);
            }
            x = UI_WIDTH * 0.5f - tw * 0.5f;
            for (k = 0; k < nc; k++)
            {
                float w = UiTextWidth(UI_BOLD, 14, chip[k]) + 22;
                int last = k == nc - 1;
                D3DCOLOR fill = k == 0 ? UiAlpha(UI_COL_ACCENT, 0.35f) : last ? D3DCOLOR_ARGB(0, 0, 0, 0) : D3DCOLOR_ARGB(38, 255, 255, 255);
                UiRoundRect(x, 572, w, 24, 12, fill, fill);
                UiRoundRing(x, 572, w, 24, 12, 1.0f, k == 0 ? UiAlpha(UI_COL_ACCENT_HI, 0.8f) : UI_COL_LINE);
                UiText(UI_BOLD, 14, x + w * 0.5f, 584, k == 0 ? UI_COL_TEXT : last ? UI_COL_TEXT3 : UI_COL_TEXT2, chip[k], UI_CENTER);
                x += w + 8;
            }
            UiTextFit(UI_REGULAR, 14, 560, g->file, buf, sizeof(buf));
            UiText(UI_REGULAR, 14, UI_WIDTH * 0.5f, 614, UI_COL_TEXT3, buf, UI_CENTER);
            if (st.bulk)
            {
                if (st.done) _snprintf(line, sizeof(line), Tr(T_ART_PROGRESS), st.done, st.total);
                else _snprintf(line, sizeof(line), "%s", Tr(T_ART_CONNECTING));
                line[sizeof(line) - 1] = 0;
                UiTextFit(UI_REGULAR, 14, 300, line, buf, sizeof(buf));
                UiText(UI_REGULAR, 14, UI_SAFE_X, 614, UI_COL_TEXT2, buf, UI_LEFT);
            }
        }
        if (status[0])
        {
            UiTextFit(UI_REGULAR, 15, 520.0f, status, buf, sizeof(buf));
            UiText(UI_REGULAR, 15, UI_SAFE_X, 104, UI_COL_TEXT3, buf, UI_LEFT);
        }
        UiScreenFooter(Tr(s_cfg.listView && n ? T_FOOT_GAMES_LIST : T_FOOT_GAMES));
        if (toast)
        {
            DWORD age = GetTickCount() - toastAt;
            if (age < toastLife) UiToast(toast, (float)age, (float)toastLife);
            else toast = NULL;
        }
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
        {
            static int s_firstShown;
            if (!s_firstShown) { s_firstShown = 1; StartMark("games list: first picture"); }
        }
    }
}

static int IniInt(const char *path, const char *key, int def)
{
    char line[256];
    size_t kl = strlen(key);
    int v = def;
    FILE *f = fopen(path, "r");
    if (!f) return def;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == '=') v = atoi(line + kl + 1);
    fclose(f);
    return v;
}

static void IniString(const char *path, const char *key, char *out, size_t size)
{
    char line[2048];
    size_t kl = strlen(key), n;
    FILE *f = fopen(path, "r");
    out[0] = 0;
    if (!f) return;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == '=')
        {
            strncpy(out, line + kl + 1, size - 1);
            out[size - 1] = 0;
            n = strlen(out);
            while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
        }
    fclose(f);
}

static int IniFlag(const char *path, const char *key) { return IniInt(path, key, 0); }

static void KeepSessionLog(void)
{
    static const char *mark = "game:\\cache\\logs\\user_session";
    if (GetFileAttributesA(mark) != 0xFFFFFFFFu && GetFileAttributesA("game:\\harissacube.log") != 0xFFFFFFFFu)
    {
        if (GetFileAttributesA("game:\\cache\\logs\\session_2.log") != 0xFFFFFFFFu) DeleteFileA("game:\\cache\\logs\\session_3.log");
        MoveFileA("game:\\cache\\logs\\session_2.log", "game:\\cache\\logs\\session_3.log");
        MoveFileA("game:\\cache\\logs\\session_1.log", "game:\\cache\\logs\\session_2.log");
        MoveFileA("game:\\harissacube.log", "game:\\cache\\logs\\session_1.log");
        DeleteFileA(mark);
    }
    if (!IniInt("game:\\harissacube.ini", "autorun", 0))
    {
        HANDLE h;
        CreateDirectoryA("game:\\cache", NULL);
        CreateDirectoryA("game:\\cache\\logs", NULL);
        h = CreateFileA(mark, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
}

int __cdecl main()
{
    IDirect3D9 *d3d;
    IDirect3DDevice9 *dev = NULL;
    D3DPRESENT_PARAMETERS pp;
    int tests = 0, checks = 0, failures, xenia;
    char status[256], jit[128];

    QueryPerformanceCounter(&s_startT0);
    KeepSessionLog();
    LogStart();
    StartMark("log started");
    CX_INFO("[main] KixCube360 %s (Xbox 360), %s-endian, %d-bit pointers", CX_VERSION_STRING, CX_HOST_BIG_ENDIAN ? "big" : "little",
            (int)(sizeof(void *) * 8));
    xenia = IniFlag("game:\\harissacube.ini", "xenia");
    if (xenia) cx_fenv_disable_host_flags();

    failures = 0;
    CX_INFO("[main] UNIT %s: %d tests, %d checks, %d failures", failures ? "FAILED" : "PASSED", tests, checks, failures);
    StartMark("unit tests");
    if (xenia) strcpy(jit, "generated code: not tried (Xenia)");
    else
    {
        int ok = JitSelfTest(jit, sizeof(jit));
        CX_INFO("[main] %s: %s", jit, ok ? "OK" : "FAILED");
        NiProbe();
        if (ok) JitBench();
        GpuBench();
        {
            int axn = IniInt("game:\\harissacube.ini", "axbench", 0);
            if (axn > 0) cx_ax_bench((u32)axn, MftbClock, 3.2e9 / 49.875e6);
            axn = IniInt("game:\\harissacube.ini", "zeldatest", 0);
            if (axn > 0 && cx_zelda_selftest((u32)axn, 12345)) failures++;
            axn = IniInt("game:\\harissacube.ini", "zeldabench", 0);
            if (axn > 0) cx_zelda_bench((u32)axn, MftbClock, 3.2e9 / 49.875e6);
        }
        if (!ok) failures++;
    }
    StartMark("generated code check");
    _snprintf(status, sizeof(status), "Unit tests: %d tests, %d checks, %d failures\n%s", tests, checks, failures, jit);
    status[sizeof(status) - 1] = 0;
    if (!failures) status[0] = 0;

    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    ZeroMemory(&pp, sizeof(pp));
    pp.BackBufferWidth = 1280;
    pp.BackBufferHeight = 720;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.EnableAutoDepthStencil = FALSE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    pp.RingBufferParameters.SecondarySize = (DWORD)IniInt("game:\\harissacube.ini", "ringmb", 8) << 20;
    pp.RingBufferParameters.SegmentCount = 32;
    if (!d3d || FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev)))
    {
        CX_ERROR("[main] CreateDevice failed");
        dev = NULL;
    }
    StartMark("Direct3D device");
    if (dev && IniInt("game:\\harissacube.ini", "gpuprobe", 0))
    {
        extern void XbGpuProbe(IDirect3DDevice9 *dev);
        XbGpuProbe(dev);
    }
    if (IniInt("game:\\harissacube.ini", "memprobe", 0))
    {
        extern void XbMemProbe(void);
        XbMemProbe();
    }
    ConfigDefaults(&s_cfg);
    if (xenia) s_cfg.jit = 0;
    ConfigParseFile(&s_cfg, "game:\\harissacube.ini");
    {
        char v[16];
        IniString("game:\\harissacube.ini", "log", v, sizeof(v));
        s_logForced = v[0] ? ConfigLogMode(v) : -1;
        IniString("game:\\harissacube.ini", "autogame", v, sizeof(v));
        if (s_logForced < 0 && (IniInt("game:\\harissacube.ini", "autorun", 0) || v[0])) s_logForced = 0;
    }
    {
        char dir[64];
        _snprintf(dir, sizeof(dir), "%s:\\config", s_logDrive);
        dir[sizeof(dir) - 1] = 0;
        CreateDirectoryA(dir, NULL);
        _snprintf(s_settingsPath, sizeof(s_settingsPath), "%s:\\config\\settings.ini", s_logDrive);
        s_settingsPath[sizeof(s_settingsPath) - 1] = 0;
        if (ConfigParseFile(&s_cfg, s_settingsPath)) CX_INFO("[main] settings from %s", s_settingsPath);
    }
    if (!IniInt("game:\\harissacube.ini", "audio", 1)) { CX_INFO("[audio] off (audio=0)"); }
    else if (!xenia) xb_audio_init();
    { extern int s_voiceLog; s_voiceLog = IniInt("game:\\harissacube.ini", "audiolog", 0); }
    xb_audio_set_stretch(IniInt("game:\\harissacube.ini", "audiostretch", 1));
    {
        int at = IniInt("game:\\harissacube.ini", "audiothread", 4);
        if (!xenia && IniInt("game:\\harissacube.ini", "audio", 1) && at > 0 && at < 6) xb_audio_start_thread(at);
    }
    StartMark("settings and audio");
    ExitTraceCheck();
    StartMark("exit trace check");
    s_exitHangTest = IniInt("game:\\harissacube.ini", "exithang", 0);
    ApplyConfig(&s_cfg);
    IniString("game:\\harissacube.ini", "autogame", s_autoGame, sizeof(s_autoGame));
    s_autoCycle = IniInt("game:\\harissacube.ini", "autocycle", 0);
    {
        int mb = IniInt("game:\\harissacube.ini", "zippiece", 0);
        if (mb > 0 && mb < 4095) ZIP_PIECE = (u64)mb << 20;
    }
    IniString("game:\\harissacube.ini", "autonext", s_autoNext, sizeof(s_autoNext));
    s_jitProf = IniFlag("game:\\harissacube.ini", "jitprof");
    s_profFrom = IniInt("game:\\harissacube.ini", "jitproffrom", 0);
    s_softGpu = IniFlag("game:\\harissacube.ini", "softgpu");
    s_hwGpu = IniInt("game:\\harissacube.ini", "hwgpu", 1);
    s_gpuThread = IniInt("game:\\harissacube.ini", "gputhread", 1);
    s_parseThread = IniInt("game:\\harissacube.ini", "parsethread", -1);
    s_cpuThread = IniInt("game:\\harissacube.ini", "cputhread", 0);
    s_rtThread = IniInt("game:\\harissacube.ini", "rtthread", 2);
    s_inFlight = IniInt("game:\\harissacube.ini", "inflight", 1);
    s_speedLimit = IniInt("game:\\harissacube.ini", "speedlimit", 1);
    {
        extern int g_cxGatherRam, g_cxGatherDirectOn;
        g_cxGatherRam = IniInt("game:\\harissacube.ini", "gatherram", 0);
        {
            extern int g_cxGatherBulk, g_cxGpuRunDirect;
            g_cxGatherBulk = IniInt("game:\\harissacube.ini", "gatherbulk", 1);
            g_cxGpuRunDirect = IniInt("game:\\harissacube.ini", "gpurundirect", 1);
        }
        g_cxGatherDirectOn = IniInt("game:\\harissacube.ini", "gatherdirect", 1);
    }
    s_spinTicks = (u32)IniInt("game:\\harissacube.ini", "spinus", 200) * 50;
    if (s_inFlight < 1) s_inFlight = 1;
    { extern int g_cxDspLog; g_cxDspLog = IniInt("game:\\harissacube.ini", "dsplog", 0); }
    {
        int ms = IniInt("game:\\harissacube.ini", "logms", 500);
        s_logMs = ms < 10 ? 10 : ms > 5000 ? 5000 : ms;
    }
    g_cxGpuFlush = IniInt("game:\\harissacube.ini", "gpuflush", 0);
    g_cxGxMerge = IniInt("game:\\harissacube.ini", "gxmerge", 0);
    { extern int g_cxAxWorker; g_cxAxWorker = IniInt("game:\\harissacube.ini", "axworker", 1);
      extern int g_cxAxLatency; g_cxAxLatency = IniInt("game:\\harissacube.ini", "axlatency", 500000); }
    g_cxZeldaProf.on = IniInt("game:\\harissacube.ini", "zeldaprof", 0);
    g_cxZeldaProf.clock = MftbClock;
    g_cxAxDebug = IniInt("game:\\harissacube.ini", "axdebug", 0);
    g_cxAxOld = IniInt("game:\\harissacube.ini", "axold", 0);
    if (g_cxAxOld == 1) g_cxAxOld = 15;
    s_dspThread = IniInt("game:\\harissacube.ini", "dspthread", 4);
    s_dspLatency = (u32)IniInt("game:\\harissacube.ini", "dsplatency", 40000);
    s_dspWindow = (u32)IniInt("game:\\harissacube.ini", "dspwindow", 16384);
    g_cxGxDrawTiming = IniInt("game:\\harissacube.ini", "drawtiming", 0);
    g_cxGxZFreeze = IniInt("game:\\harissacube.ini", "zfreeze", 1);
    g_cxGxHugeDrop = IniInt("game:\\harissacube.ini", "hugedrop", 1);
    g_cxPsIndFix = IniInt("game:\\harissacube.ini", "indfix", 1);
    g_cxPsTevExact = IniInt("game:\\harissacube.ini", "tevexact", 1);
    g_cxGxZTexEarly = IniInt("game:\\harissacube.ini", "ztexearly", 1);
    g_cxGxVtxSkip = IniInt("game:\\harissacube.ini", "vtxskip", 1);
    g_cxGxZfCulled = IniInt("game:\\harissacube.ini", "zfculled", 1);
    g_cxGxMips = IniInt("game:\\harissacube.ini", "mipmaps", 1);
    g_cxGxZFreezePix = (float)IniInt("game:\\harissacube.ini", "zfpix", 50) / 100.0f;
    g_cxGxQuadsVs = IniInt("game:\\harissacube.ini", "gxquadsvs", 3);
    g_cxGxLoadScratch = IniInt("game:\\harissacube.ini", "rtloadscratch", 0);
    g_cxGxLoadWarm = IniInt("game:\\harissacube.ini", "rtloadwarm", 0);
    g_cxGxVtxJit2 = IniInt("game:\\harissacube.ini", "vtxjit2", 1);
    g_cxGxVtxDump = IniInt("game:\\harissacube.ini", "vtxdump", 0);
    g_cxGxPrefetch = IniInt("game:\\harissacube.ini", "rtprefetch", 0);
    {
        int v = IniInt("game:\\harissacube.ini", "gpulatency", -1);
        g_cxGpuLatencyForce = v >= 0;
        s_gpuLatency = v >= 0 ? (u32)v : 200000;
        g_cxGpuLatencyBig = (u32)IniInt("game:\\harissacube.ini", "gpulatencybig", 0);
    }
    s_rtRingKb = (u32)IniInt("game:\\harissacube.ini", "rtringkb", 16384);
    s_ptBufKb = (u32)IniInt("game:\\harissacube.ini", "ptbufkb", 4096);
    s_gpuWindow = (u32)IniInt("game:\\harissacube.ini", "gpuwindow", 131072);
    s_vtxParse = IniInt("game:\\harissacube.ini", "vtxparse", -1);
    s_xfSnap = IniInt("game:\\harissacube.ini", "xfsnap", -1);
    s_render2 = IniInt("game:\\harissacube.ini", "render2", 2);
    s_render2Thread = IniInt("game:\\harissacube.ini", "render2thread", 4);
    s_render2Kb = (u32)IniInt("game:\\harissacube.ini", "render2kb", 4096);
    s_render2Spin = (u32)IniInt("game:\\harissacube.ini", "render2spin", 200);
    s_vtxJit = IniInt("game:\\harissacube.ini", "vtxjit", 1);
    {
        extern int g_cxGpuNoDraw;
        g_cxGpuNoDraw = IniInt("game:\\harissacube.ini", "rtnodraw", 0);
    }
    s_gatherLimit = IniInt("game:\\harissacube.ini", "gatherlimit", 4096);
    s_hpStores = IniInt("game:\\harissacube.ini", "hpstores", 0);
    s_niFlush = IniFlag("game:\\harissacube.ini", "niflush");
    g_cxHostNi = IniInt("game:\\harissacube.ini", "hostni", 0);
    s_codeCheck = IniInt("game:\\harissacube.ini", "codecheck", -1);
    s_frameSkipIni = IniInt("game:\\harissacube.ini", "frameskip", RTSKIP_UNSET);
    s_frameSkip = s_frameSkipIni != RTSKIP_UNSET ? s_frameSkipIni : 0;
    {
        char t[16];
        IniString("game:\\harissacube.ini", "drawfn", t, sizeof(t));
        g_cxDrawFnPc = (u32)strtoul(t, NULL, 16);
    }
    s_rtSkipIni = IniInt("game:\\harissacube.ini", "rtskip", RTSKIP_UNSET);
    s_cpuClockIni = IniInt("game:\\harissacube.ini", "cpuclock", CPUCLOCK_UNSET);
    {
        char v[16];
        IniString("game:\\harissacube.ini", "discspeed", v, sizeof(v));
        s_discSpeedIni = v[0] ? ConfigDiscSpeed(v) : -1;
    }
    s_saveStateAt = IniInt("game:\\harissacube.ini", "savestate", 0);
    s_loadState = IniFlag("game:\\harissacube.ini", "loadstate");
    IniString("game:\\harissacube.ini", "statefile", s_stateFile, sizeof(s_stateFile));
    IniString("game:\\harissacube.ini", "savefile", s_saveFile, sizeof(s_saveFile));
    g_gxCpuTransform = !IniInt("game:\\harissacube.ini", "gputransform", 1);
    {
        char st[32] = "";
        IniString("game:\\harissacube.ini", "rtskiptex", st, sizeof(st));
        g_gxSkipTex = (u32)strtoul(st, NULL, 16);
    }
    g_gxKeyDiff = IniInt("game:\\harissacube.ini", "rtkeydiff", 0);
    g_gxNoBreak = IniInt("game:\\harissacube.ini", "rtnobreak", 0);
    g_cxGxVCache = IniInt("game:\\harissacube.ini", "rtvcache", 0);
    {
        extern int g_cxDlSkip;
        g_cxDlSkip = IniInt("game:\\harissacube.ini", "rtdlskip", 0);
        extern int g_cxDlCache, g_cxDlCheck, g_cxDlcPrefix, g_cxDlcMinIndices, g_cxDlcDump;
        g_cxDlcDump = IniInt("game:\\harissacube.ini", "dldump", 0);
        {
            extern int g_cxDlcLog;
            g_cxDlcLog = IniInt("game:\\harissacube.ini", "dllog", 0);
        }
        {
            extern int g_cxDlcSuffix, g_cxDlcMixed;
            g_cxDlcMixed = IniInt("game:\\harissacube.ini", "rtdlmixed", 1);
            g_cxDlcSuffix = IniInt("game:\\harissacube.ini", "rtdlsuffix", 1);
        }
        g_cxDlcMinIndices = IniInt("game:\\harissacube.ini", "rtdlmin", 64);
        g_cxDlcPrefix = IniInt("game:\\harissacube.ini", "rtdlprefix", 1);
        {
            extern int g_cxDlcHashAll;
            g_cxDlcHashAll = IniInt("game:\\harissacube.ini", "rtdlhashall", 0);
            extern int g_cxDlcSlotState;
            g_cxDlcSlotState = IniInt("game:\\harissacube.ini", "rtdlslot", 1);
            {
                extern int g_cxDlcKeyOld, g_cxDlcHashFnv;
                g_cxDlcHashFnv = !IniInt("game:\\harissacube.ini", "rtdlhash", 1);
                g_cxDlcKeyOld = !IniInt("game:\\harissacube.ini", "rtdlkey", 1);
                extern int g_cxDlcMemo;
                g_cxDlcMemo = IniInt("game:\\harissacube.ini", "rtdlmemo", 1);
            }
            g_cxGxLdCache = IniInt("game:\\harissacube.ini", "rtldcache", 1);
        }
        g_cxDlCache = IniInt("game:\\harissacube.ini", "rtdlcache", 1);
        g_cxDlCheck = IniInt("game:\\harissacube.ini", "rtdlcheck", 8);
    }
    g_gxBatchMax = IniInt("game:\\harissacube.ini", "rtbatchmax", 0);
    g_gxBatchSkip = IniInt("game:\\harissacube.ini", "rtbatchskip", 0);
    g_gxCopyWhite = IniInt("game:\\harissacube.ini", "rtcopywhite", 0);
    g_gxViCrop = IniInt("game:\\harissacube.ini", "vicrop", 1);
    g_gxCopyPart = IniInt("game:\\harissacube.ini", "copypart", 1);
    g_gxXfbStride = IniInt("game:\\harissacube.ini", "xfbstride", 1);
    g_gxClearQuad = IniInt("game:\\harissacube.ini", "rtclearquad", 1);
    g_gxCopyNoClear = IniInt("game:\\harissacube.ini", "rtcopynoclear", 0);
    g_gxLogBatch = IniInt("game:\\harissacube.ini", "gxlogbatch", 0);
    {
        extern int g_gxPsDiff, g_gxVsDiff, g_gxNoConst;
        g_gxVsDiff = IniInt("game:\\harissacube.ini", "rtvsdiff", 1);
        g_gxPsDiff = IniInt("game:\\harissacube.ini", "rtpsdiff", 1);
        g_gxNoConst = IniInt("game:\\harissacube.ini", "rtnoconst", 0);
    }
    g_gxOnePs = IniInt("game:\\harissacube.ini", "rtoneps", 0);
    g_gxZResolve = IniInt("game:\\harissacube.ini", "zresolve", 1);
    g_gxNoPix = IniInt("game:\\harissacube.ini", "rtnopix", 0);
    g_gxTexLowMb = IniInt("game:\\harissacube.ini", "texlowmb", 48);
    g_gxCopyRam = IniInt("game:\\harissacube.ini", "copyram", 1);
    { extern int g_cxDepthCopyOld; g_cxDepthCopyOld = IniInt("game:\\harissacube.ini", "depthcopyold", 0); }
    g_gxXfbFilter = IniInt("game:\\harissacube.ini", "xfbfilter", 1);
    g_gxLogicBlend = IniInt("game:\\harissacube.ini", "logicblend", 1);
    g_gxZBlendOld = IniInt("game:\\harissacube.ini", "zblendold", 0);
    s_heapCheck = IniInt("game:\\harissacube.ini", "heapcheck", 0);
    g_gxNoCall = IniInt("game:\\harissacube.ini", "rtnocall", 0);
    g_gxDrawMode = IniInt("game:\\harissacube.ini", "rtdrawmode", 0);
    g_gxTexQuick = IniInt("game:\\harissacube.ini", "texquick", 64);
    g_gxTexCacheFast = IniInt("game:\\harissacube.ini", "texcachefast", 1) != 0;
    CX_INFO("[xgx] texture last-entry cache: %s (texcachefast=%d)", g_gxTexCacheFast ? "on" : "off", g_gxTexCacheFast);
    g_cxTexQuickFullForce = IniInt("game:\\harissacube.ini", "texfullkb", -1);
    g_cxTexQuickFmtForce = IniInt("game:\\harissacube.ini", "texfullfmt", -1);
    {
        extern int g_cxWiiDiTiming;
        g_cxWiiDiTiming = IniInt("game:\\harissacube.ini", "ditiming", 1);
    }
    {
        char wp[16];
        extern u32 g_cxWatchPc;
        IniString("game:\\harissacube.ini", "watchpc", wp, sizeof(wp));
        g_cxWatchPc = (u32)strtoul(wp, NULL, 16);
    }
    g_gxDebug = IniInt("game:\\harissacube.ini", "gxdebug", 0);
    g_gxLogFrame = IniInt("game:\\harissacube.ini", "gxlog", -1);
    g_gxShaderAsync = IniInt("game:\\harissacube.ini", "shaderasync", 1);
    g_xbShaderThread = IniInt("game:\\harissacube.ini", "shaderthread", 3);
    g_xbShaderThread2 = IniInt("game:\\harissacube.ini", "shaderthread2", 1);
    g_xbShaderFlags = (u32)IniInt("game:\\harissacube.ini", "shaderflags", 0);
    s_shotEvery = (u32)IniInt("game:\\harissacube.ini", "shotevery", 0);
    s_sceneAt = (u32)IniInt("game:\\harissacube.ini", "scenedump", 0);
    s_sceneFrames = (u32)IniInt("game:\\harissacube.ini", "sceneframes", 1);
    s_shotAt = (u32)IniInt("game:\\harissacube.ini", "shotfrom", 0);
    s_shotTo = (u32)IniInt("game:\\harissacube.ini", "shotto", 0x7FFFFFFF);
    {
        char shots[160], *p = shots;
        IniString("game:\\harissacube.ini", "shots", shots, sizeof(shots));
        while (*p && s_shotCount < 16)
        {
            char *e;
            u32 v = (u32)strtoul(p, &e, 10);
            if (e == p) break;
            s_shots[s_shotCount++] = v;
            p = e;
            while (*p == ',' || *p == ' ') p++;
        }
    }
    s_menuAt = (u32)IniInt("game:\\harissacube.ini", "menuat", 0);
    g_settingsTest = IniInt("game:\\harissacube.ini", "settingstest", 0);
    IniString("game:\\harissacube.ini", "menupad", g_uiPadScript, sizeof(g_uiPadScript));
    g_uiPadMs = IniInt("game:\\harissacube.ini", "menupadms", 1200);
    s_jitMap = IniFlag("game:\\harissacube.ini", "jitmap");
    {
        char mwText[256];
        const char *t = mwText;
        IniString("game:\\harissacube.ini", "memwrite", mwText, sizeof(mwText));
        while (*t && s_memWriteN < 16)
        {
            u32 c = (u32)strtoul(t, (char **)&t, 16), v = 0;
            if (*t == ':') v = (u32)strtoul(t + 1, (char **)&t, 16);
            s_memWrite[s_memWriteN][0] = c; s_memWrite[s_memWriteN][1] = v; s_memWriteN++;
            CX_INFO("[test] memwrite %08X %08X", c, v);
            while (*t == ',' || *t == ' ') t++;
        }
    }
    {
        static char padText[2048];
        char err[128];
        IniString("game:\\harissacube.ini", "autopad", padText, sizeof(padText));
        if (padText[0])
        {
            if (cx_padscript_parse(&s_padScript, padText, err, sizeof(err)))
                CX_WARN("[pad] autopad: %s (%u events kept)", err, s_padScript.count);
            s_hasPadScript = s_padScript.count != 0;
            CX_INFO("[pad] autopad: %u events", s_padScript.count);
        }
    }
    {
        char t[128];
        const char *q = t;
        IniString("game:\\harissacube.ini", "extswap", t, sizeof(t));
        while (*q && s_extSwapN < 8)
        {
            char *e;
            unsigned long f = strtoul(q, &e, 10), x;
            if (*e != ':') break;
            x = strtoul(e + 1, &e, 10);
            s_extSwap[s_extSwapN][0] = f;
            s_extSwap[s_extSwapN][1] = x;
            s_extSwapN++;
            q = *e == ',' ? e + 1 : e;
            if (!*e) break;
        }
    }
    {
        char pcText[16];
        IniString("game:\\harissacube.ini", "jitprofpc", pcText, sizeof(pcText));
        s_jitProfPc = (u32)strtoul(pcText, NULL, 16);
    }
    s_cpuTrace = IniInt("game:\\harissacube.ini", "cputrace", 0);
    s_cpuTraceCycles = IniInt("game:\\harissacube.ini", "cputracecycles", 50000);
    {
    }
    SettingsSetLangFile(s_settingsPath);
    {
        int lang = s_cfg.lang[0] ? LangFromCode(s_cfg.lang) : -1;
        if (lang >= 0) LangSet(lang);
        else if (dev && !IniFlag("game:\\harissacube.ini", "autorun") && !xenia)
        {
            lang = LanguageScreen(dev, LangFromConsole(), 1);
            LanguageChange(&s_cfg, lang < 0 ? LANG_EN : lang);
        }
        else
            LangSet(LangFromConsole());
    }
    StartMark("ini keys");
    if (dev)
        GameBrowser(dev, status, IniFlag("game:\\harissacube.ini", "disccrc"), IniFlag("game:\\harissacube.ini", "disccheck"),
                    IniFlag("game:\\harissacube.ini", "autorun"));

    ExitStep("leaving the games list");
    if (s_exitHangTest == 2) Sleep(INFINITE);
    xb_audio_shutdown();
    CX_INFO("[main] leaving");
    LogStop();
    ExitStep("dashboard");
    if (!xenia) XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
    return 0;
}
