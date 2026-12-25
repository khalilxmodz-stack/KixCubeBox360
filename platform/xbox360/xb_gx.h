// HarissaCube - GameCube and Wii emulator for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#ifndef XB_GX_H
#define XB_GX_H

#include <xtl.h>

#include "../../core/common/cx_types.h"

struct CxSystem;
struct XbGx;

extern int g_gxCpuTransform;
extern int g_gxKeyDiff;
extern int g_gxNoBreak;
extern int g_gxBatchMax, g_gxBatchSkip;
extern int g_gxLogBatch;
extern int g_gxClearQuad;
extern int g_gxCopyWhite, g_gxCopyNoClear;
extern int g_gxCopyPart;
extern int g_gxXfbStride;
extern int g_gxViCrop;
extern int g_gxOnePs;
extern int g_gxZResolve;
extern int g_gxNoPix;
extern int g_gxTexLowMb;
extern int g_gxXfbFilter;
extern int g_gxLogicBlend;
extern int g_gxZBlendOld;
extern void (*g_xbExitStep)(const char *step);
extern u32 g_gxSkipTex;
extern int g_gxVbRing;
extern volatile u32 g_xbViW, g_xbViH;
extern int g_gxNoCall;
extern int g_gxDrawMode;
extern int g_gxTexQuick;
extern int g_gxTexCacheFast;
extern int g_gxDebug;
extern int g_gxLogFrame;
extern int g_gxShaderAsync;

XbGx *xb_gx_create(CxSystem *sys, IDirect3DDevice9 *dev);
void xb_gx_free(XbGx *x);
int xb_gx_new_frame(XbGx *x);
void xb_gx_present(XbGx *x, u32 xfbAddr, void (*overlay)(void *user), void *user);
void xb_gx_present_ram(XbGx *x, u32 xfbAddr, void (*overlay)(void *user), void *user);
extern volatile u32 g_xbRamXfbW, g_xbRamXfbH, g_xbRamXfbLine;

struct XbGxView
{
    int stretch;
    int zoom;
    int offsetX, offsetY;
    int filter;
    int brightness;
    int vsync;
    int texFilter;
    int fxaa;
    int sharpen, blur;
    int screen;
};
void xb_gx_set_view(const XbGxView *v);

extern int g_gxCopyRam;
extern u32 g_gxCopyLive;
void xb_gx_copies_to_ram(XbGx *x);

int xb_gx_test_readback(XbGx *x, u32 w, u32 h, u32 *argb, u32 *depth);

void xb_gx_request_shot(XbGx *x, const char *path);

extern const volatile u64 *g_gxCpuFrames;

struct XbGxStats
{
    u32 draws, drawCalls, vertices, shaderCompiles, shaderFails, textureUploads, efbCopies, xfbCopies, presents;
    u32 textureCacheHits, textureCacheMisses, textureCacheFastHits;
    u32 textureCacheRefreshes, textureCacheUpdates, textureCacheEvictions, textureCacheEntries;
    u32 efbCopyHits;
    u32 efbCopyParts;
    u32 efbCopyDepth;
    u32 dlcPauses;
    u32 dlcStores, dlcStoreKB, dlcStoreIdx, dlcStrides;
    u32 dlcFullV, dlcFullI, dlcTooBig;
    u32 xfbDropped;
    u32 xfbFiltered;
    u64 tDraw, tTexture, tDecode;
    u64 tSetup, tCall, tConsts, tAppend;
    u64 tCopy;
    u64 tPresent, tSwap;
    u64 tFlushed;
    u64 tBegin, tFill, tEnd, callBytes;
    u32 fenceProbes, fenceDone;
    u32 upSplits;
    u32 breaks[12];
    u32 merged, mergeFail[5];
    u32 keyDiff[11];
    u32 keyBits[16];
    u32 pipeDiff[12];
};
void xb_gx_stats(XbGx *x, XbGxStats *out, int reset);

void xb_gx_shader_cache(XbGx *x, const char *path);
struct XbShaderStats;
void xb_gx_shader_stats(XbGx *x, XbShaderStats *out, u32 *skipped);

#endif
