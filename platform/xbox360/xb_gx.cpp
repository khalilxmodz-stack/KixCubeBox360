// HarissaCube - GameCube and Wii emulator for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#include "xb_gx.h"
#include "xb_shader_store.h"

#include <xgraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#include "../../core/common/cx_log.h"

void CachePath(char *path, size_t n, const char *name);
#include "../../core/gx/cx_gx.h"
#include "../../core/hw/cx_hw.h"

#define EDRAM_EFB_COLOR 720
#define EDRAM_EFB_DEPTH 984
#define EDRAM_EFB_ZCOLOR 1248
#define EDRAM_CONVERT 1512
#define XFB_SLOTS 8
#define COPY_SLOTS 128
#define MAX_TEXTURES 2500
#define GARBAGE_BYTES (16u << 20)
#define CHUNK_VERTICES 2997
#define NUM_PS_CONSTANTS 34
#define BATCH_VERTICES 8190
#define VS_BATCH_VERTICES 16384
#define VS_BATCH_INDICES 49152
#define RING_V_BYTES (16u << 20)
#define RING_I_COUNT (2u << 20)
#define DLC_V_BYTES (24u << 20)
#define DLC_I_COUNT (4u << 20)
#define RING_SEGS 16

struct ShaderRef
{
    void *sh;
    u64 key;
    int state;
};

struct TexEntry
{
    IDirect3DTexture9 *tex;
    u64 hash;
    u64 quick;
    u32 checked;
    u32 used;
    u32 gen;
    u32 inval;
    CxGxTex src;
    int tiled;
};

enum { LIVE_MAX = 16, RB_W = 1024, RB_H = 512 };

struct CopySlot
{
    IDirect3DTexture9 *tex;
    u32 texW, texH;
    u32 addr, x, y, w, h, half;
    u32 made;
    u32 format;
    u32 used;
    u64 usedVi;
    int valid;
};

enum { PRE_SLOTS = 8 };
struct PreSlot
{
    IDirect3DTexture9 *tex;
    u32 texW, texH;
    u32 line;
    u32 stamp;
};

struct XfbSlot
{
    IDirect3DTexture9 *tex;
    u32 addr, x, y, w, h;
    u32 stride;
    u32 made;
    int valid;
    float yScale;
};

struct PresentVtx
{
    float x, y, u, v;
};

struct XbGx
{
    CxGxBackend be;
    CxSystem *sys;
    IDirect3DDevice9 *dev;
    IDirect3DSurface9 *backBuffer, *efbColor, *efbDepth, *efbZColor, *convert;
    IDirect3DTexture9 *copySrc;
    IDirect3DTexture9 *copySrcZ;
    D3DTexture *copySrcZA;
    IDirect3DVertexShader9 *vsQuad;
    std::map<u32, IDirect3DPixelShader9 *> copyShaders;
    DWORD rsWrite1;
    IDirect3DVertexDeclaration9 *decl, *declPresent;
    IDirect3DVertexShader9 *vs, *vsPresent;
    std::vector<DWORD> vsCode;
    std::map<IDirect3DPixelShader9 *, IDirect3DVertexShader9 *> vsByPs;
    IDirect3DPixelShader9 *psPresent, *psFallback, *psSolid;
    IDirect3DVertexShader9 *vsSolid;
    std::map<int, IDirect3DPixelShader9 *> psDisplay;
    IDirect3DTexture9 *dummy;
    IDirect3DTexture9 *shotTex;
    IDirect3DTexture9 *rbTex[2];
    DWORD rbFence[2];
    struct RbEntry { u32 addr, px, py, w, h, format; u64 frame; } rbE[2][LIVE_MAX];
    u32 rbN[2], rbCur;
    u32 live[LIVE_MAX], liveN;
    u32 *rbUntiled;
    u32 rbStats[4];
    struct RbLast { u32 addr, len; u8 *data; } rbLast[LIVE_MAX];
    u32 xfbCopies;
    u32 lowMemPasses, garbageNow;
    u32 garbageBytes;
    char shotPath[260];
    std::map<u64, ShaderRef> shaders;
    struct PsSlot
    {
        u64 hash;
        IDirect3DPixelShader9 *ps;
    } psCache[64];
    u64 lastVsHash;
    IDirect3DVertexShader9 *lastVs;
    XbShaderStore *store;
    u32 skipped;
    std::map<u64, TexEntry> textures;
    u64 lastTextureKey;
    TexEntry *lastTextureEntry;
    std::vector<IDirect3DTexture9 *> garbage;
    std::vector<u32> decodeBuf;
    CopySlot copies[COPY_SLOTS];
    PreSlot pre[PRE_SLOTS];
    u32 preStamp;
    u32 copyGen;
    struct Bound
    {
        u64 key;
        u32 frame, copyGen, sampler;
        IDirect3DTexture9 *tex;
        float map[4];
        int valid;
    } bound[8];
    XfbSlot xfb[XFB_SLOTS + 1];
    u32 xfbCounter;
    u32 lastXfb;
    int holdXfb;
    int ramShow;
    u32 frame;
    int efbBound;
    int newFrame;
    DWORD rsCull, rsZEnable, rsZFunc, rsZWrite, rsBlend, rsSrc, rsDst, rsOp, rsWrite;
    DWORD rsSepAlpha;
    RECT scissor;
    IDirect3DPixelShader9 *curPs;
    CxGxPipe batchPipe;
    CxGxVertex *batch;
    u32 batchN;
    std::map<u64, ShaderRef> vshaders;
    std::map<u32, IDirect3DVertexDeclaration9 *> vdecls;
    CxGxPipe vsPipe;
    u64 vsKey;
    CxGxVsKey vsKeyCopy;
    u64 vsKeyPrev;
    u32 vsStride;
    IDirect3DVertexShader9 *vsShader;
    IDirect3DVertexDeclaration9 *vsDecl;
    float *vsV;
    u16 *vsI;
    float *bV;
    u16 *bI;
    u8 *ringV;
    u16 *ringI;
    u32 ringHv, ringHi;
    u32 ringSafeV, ringSafeI;
    DWORD ringFenceV[RING_SEGS], ringFenceI[RING_SEGS];
    IDirect3DVertexBuffer9 ringVb;
    IDirect3DIndexBuffer9 ringIb;
    u8 *dlcV;
    u16 *dlcI;
    u32 dlcHv, dlcHi, dlcGen;
    u32 dlcFullAt, dlcPauseUntil;
    IDirect3DVertexBuffer9 dlcVb;
    IDirect3DIndexBuffer9 dlcIb;
    int fetchBatch;
    u64 fetchKey;
    u32 fetchArrays;
    u32 fetchBase[12], fetchStride[12];
    IDirect3DVertexBuffer9 fetchVb[13];
    IDirect3DVertexBuffer9 fetchHdr[2][13];
    u32 fetchHdrSel[13], fetchBoundBase[13], fetchBoundSize[13];
    float fetchBoundC[7][4];
    int fetchBoundValid;
    float pal[42][4];
    u32 palN;
    int palPn;
    int mergeBatch;
    u32 mergedDraws;
    float fetchC[7][4];
    IDirect3DVertexDeclaration9 *fetchDecl;
    std::map<u64, ShaderRef> fshaders;
    u32 *ramGpu;
    u32 *ramRunEnd;
    float logC[CX_VS_CONSTS][4];
    u32 vsN, vsNI;
    int vsConstLost;
    float psShadow[NUM_PS_CONSTANTS][4];
    int psShadowOk;
    float vsShadow[CX_VS_CONSTS][4];
    IDirect3DVertexShader9 *curVs;
    IDirect3DVertexDeclaration9 *curDecl;
    DWORD fence;
    u32 probeCount;
    char src[32768];
    XbGxStats stats;
};

__declspec(noinline) static u64 now(void) { return __mftb(); }
const volatile u64 *g_gxCpuFrames;
static u64 cpu_frames(XbGx *x) { return g_gxCpuFrames ? *g_gxCpuFrames : x->sys->frames; }

static u64 dnow(void) { return g_cxGxDrawTiming ? now() : 0; }

static void slow_check(u64 t0, const char *what, u32 a, u32 b)
{
    static u32 n;
    u64 dt;
    if (!t0) return;
    dt = __mftb() - t0;
    if (dt < 2500000 || n >= 64) return;
    n++;
    CX_WARN("[xgx] slow: %s (%u, %u) took %.1f ms", what, a, b, (double)dt / 50000.0);
}

int g_gxCpuTransform;
int g_gxTexQuick = 64;
int g_gxTexCacheFast = 1;
int g_gxNoPix;
int g_gxZResolve = 1;
int g_gxZBlendOld;
int g_gxLogicBlend = 1;
int g_gxTexLowMb = 48;
void (*g_xbExitStep)(const char *step);
int g_gxNoCall;
int g_gxVbRing;
volatile u32 g_xbViW, g_xbViH;
volatile u32 g_xbRamXfbW, g_xbRamXfbH, g_xbRamXfbLine;
u32 g_gxSkipTex;
int g_gxDrawMode;
int g_gxNoBreak;
int g_gxBatchMax, g_gxBatchSkip;
int g_gxLogBatch;
int g_gxCopyWhite, g_gxCopyNoClear;
int g_gxXfbStride = 1;
int g_gxCopyPart = 1;
int g_gxViCrop = 1;
static u32 s_frameBatch;
int g_gxPsDiff = 1;
int g_gxVsDiff = 1;
int g_gxNoConst;
int g_gxOnePs;
static IDirect3DPixelShader9 *s_onePs;
int g_gxKeyDiff;
int g_gxDebug;

static IDirect3DPixelShader9 *compile_ps(IDirect3DDevice9 *dev, const char *src)
{
    LPD3DXBUFFER code = NULL, err = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    HRESULT hr = D3DXCompileShader(src, (UINT)strlen(src), NULL, NULL, "main", "ps_3_0", 0, &code, &err, NULL);
    if (FAILED(hr))
    {
        char line[256];
        const char *p = src;
        CX_ERROR("[xgx] pixel shader compile failed (hr %08X): %s", (u32)hr, err ? (const char *)err->GetBufferPointer() : "no message");
        while (*p)
        {
            size_t n = strcspn(p, "\n");
            if (n > sizeof(line) - 1) n = sizeof(line) - 1;
            memcpy(line, p, n);
            line[n] = 0;
            CX_ERROR("[xgx]   | %s", line);
            p += n;
            if (*p == '\n') p++;
        }
        if (err) err->Release();
        return NULL;
    }
    dev->CreatePixelShader((const DWORD *)code->GetBufferPointer(), &ps);
    code->Release();
    if (err) err->Release();
    return ps;
}

static IDirect3DVertexShader9 *compile_vs(IDirect3DDevice9 *dev, const char *src, std::vector<DWORD> *keep = NULL)
{
    LPD3DXBUFFER code = NULL, err = NULL;
    IDirect3DVertexShader9 *vs = NULL;
    if (FAILED(D3DXCompileShader(src, (UINT)strlen(src), NULL, NULL, "main", "vs_3_0", 0, &code, &err, NULL)))
    {
        CX_ERROR("[xgx] vertex shader compile failed: %s", err ? (const char *)err->GetBufferPointer() : "?");
        if (err) err->Release();
        return NULL;
    }
    dev->CreateVertexShader((const DWORD *)code->GetBufferPointer(), &vs);
    if (keep)
    {
        keep->resize((code->GetBufferSize() + 3) / 4);
        memcpy(&(*keep)[0], code->GetBufferPointer(), code->GetBufferSize());
    }
    code->Release();
    if (err) err->Release();
    return vs;
}

static const char s_vsSource[] =
    "struct VIO { float4 pos : POSITION; float4 c0 : COLOR0; float4 c1 : COLOR1;\n"
    "  float3 t0 : TEXCOORD0; float3 t1 : TEXCOORD1; float3 t2 : TEXCOORD2; float3 t3 : TEXCOORD3;\n"
    "  float3 t4 : TEXCOORD4; float3 t5 : TEXCOORD5; float3 t6 : TEXCOORD6; float3 t7 : TEXCOORD7; float d : TEXCOORD9; };\n"
    "struct VOUT { float4 pos : POSITION; float4 c0 : COLOR0; float4 c1 : COLOR1;\n"
    "  float3 t0 : TEXCOORD0; float3 t1 : TEXCOORD1; float3 t2 : TEXCOORD2; float3 t3 : TEXCOORD3;\n"
    "  float3 t4 : TEXCOORD4; float3 t5 : TEXCOORD5; float3 t6 : TEXCOORD6; float3 t7 : TEXCOORD7; float4 zw : TEXCOORD8; };\n"
    "VOUT main(VIO i) { VOUT o; o.pos = i.pos; o.c0 = i.c0; o.c1 = i.c1; o.t0 = i.t0; o.t1 = i.t1; o.t2 = i.t2;\n"
    "  o.t3 = i.t3; o.t4 = i.t4; o.t5 = i.t5; o.t6 = i.t6; o.t7 = i.t7; o.zw = float4(i.d, i.pos.w, i.pos.w - i.d, 0.0); return o; }\n";

static const char s_vsPresentSource[] =
    "struct VIO { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "VIO main(float2 xy : POSITION, float2 uv : TEXCOORD0) { VIO o;\n"
    "  o.pos = float4(xy.x / 640.0 - 1.0, 1.0 - xy.y / 360.0, 0.0, 1.0); o.uv = uv; return o; }\n";

static const char s_psPresentSource[] =
    "sampler s0 : register(s0);\nfloat4 cGamma : register(c0);\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR0 { return float4(pow(saturate(tex2D(s0, uv).rgb), cGamma.x), 1.0); }\n";

static const char s_vsSolidSource[] =
    "float4 main(float2 xy : POSITION) : POSITION {\n"
    "  return float4(xy.x / 320.0 - 1.0, 1.0 - xy.y / 264.0, 0.0, 1.0); }\n";
static const char s_psSolidSource[] =
    "float4 cColor : register(c0);\nfloat4 main() : COLOR0 { return cColor; }\n";
int g_gxClearQuad = 1;

static XbGxView s_view = { 0, 100, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 };

void xb_gx_set_view(const XbGxView *v) { s_view = *v; }

static IDirect3DPixelShader9 *display_shader(XbGx *x)
{
    int crt = s_view.screen == 2 || s_view.screen == 3;
    int fxaa = crt ? 0 : s_view.fxaa ? 1 : 0, sharpen = crt ? 0 : s_view.sharpen, blur = crt || sharpen ? 0 : s_view.blur;
    int screen = s_view.screen < 0 || s_view.screen > 5 ? 0 : s_view.screen;
    int key = fxaa | (sharpen & 3) << 1 | (blur & 3) << 3 | screen << 5;
    std::map<int, IDirect3DPixelShader9 *>::iterator it = x->psDisplay.find(key);
    char head[160];
    std::string src;
    if (it != x->psDisplay.end()) return it->second;
    sprintf(head, "#define SMOOTH %d\n#define SHARPEN %d\n#define BLUR %d\n#define SCREEN %d\n", fxaa, sharpen, blur, screen);
    src = head;
    src +=
        "sampler t0 : register(s0);\n"
        "float4 rcp : register(c0);\n"
        "float4 prm : register(c1);\n"
        "float4 prm2 : register(c2);\n"
        "float4 prm3 : register(c3);\n"
        "float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
        "float3 tap(float2 uv) { return tex2D(t0, clamp(uv, prm3.xy + 0.5 * rcp.xy, prm.xy - 0.5 * rcp.xy)).rgb; }\n"
        "float3 base(float2 uv) {\n"
        "#if SMOOTH\n"
        "  uv = clamp(uv, prm3.xy + 0.5 * rcp.xy, prm.xy - 0.5 * rcp.xy);\n"
        "  float3 rgbM = tex2D(t0, uv).rgb;\n"
        "  float lNW = luma(tap(uv + float2(-0.5, -0.5) * rcp.xy));\n"
        "  float lNE = luma(tap(uv + float2( 0.5, -0.5) * rcp.xy));\n"
        "  float lSW = luma(tap(uv + float2(-0.5,  0.5) * rcp.xy));\n"
        "  float lSE = luma(tap(uv + float2( 0.5,  0.5) * rcp.xy));\n"
        "  float lM = luma(rgbM);\n"
        "  float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));\n"
        "  float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));\n"
        "  float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));\n"
        "  float reduce = max((lNW + lNE + lSW + lSE) * (0.25 / 8.0), 1.0 / 128.0);\n"
        "  float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);\n"
        "  dir = clamp(dir * rcpMin, -8.0, 8.0) * rcp.xy;\n"
        "  float3 a = 0.5 * (tap(uv + dir * (1.0 / 3.0 - 0.5)) + tap(uv + dir * (2.0 / 3.0 - 0.5)));\n"
        "  float3 b = a * 0.5 + 0.25 * (tap(uv - dir * 0.5) + tap(uv + dir * 0.5));\n"
        "  float lB = luma(b);\n"
        "  return (lB < lMin || lB > lMax) ? a : b;\n"
        "#else\n"
        "  return tap(uv);\n"
        "#endif\n"
        "}\n"
        "float3 picture(float2 uv) {\n"
        "  float3 c = base(uv);\n"
        "#if BLUR\n"
        "  float2 d = (prm.xy - prm3.xy) / prm.zw * (BLUR == 1 ? 0.75 : 1.5);\n"
        "  c = (4.0 * c + 2.0 * (tap(uv + float2(d.x, 0.0)) + tap(uv - float2(d.x, 0.0)) + tap(uv + float2(0.0, d.y)) + tap(uv - float2(0.0, d.y)))\n"
        "       + tap(uv + d) + tap(uv - d) + tap(uv + float2(d.x, -d.y)) + tap(uv + float2(-d.x, d.y))) / 16.0;\n"
        "#elif SHARPEN\n"
        "  float3 n = tap(uv - float2(0.0, rcp.y)), so = tap(uv + float2(0.0, rcp.y));\n"
        "  float3 w = tap(uv - float2(rcp.x, 0.0)), e = tap(uv + float2(rcp.x, 0.0));\n"
        "  float3 mn = min(c, min(min(n, so), min(w, e))), mx = max(c, max(max(n, so), max(w, e)));\n"
        "  float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 0.0001)));\n"
        "  float3 wt = amp * (SHARPEN == 1 ? -0.125 : -0.2);\n"
        "  c = saturate((c + wt * (n + so + w + e)) / (1.0 + 4.0 * wt));\n"
        "#endif\n"
        "  return c;\n"
        "}\n"
        "float4 main(float2 tc : TEXCOORD0) : COLOR0 {\n"
        "  float2 n = (tc.xy - prm3.xy) / (prm.xy - prm3.xy);\n"
        "#if SCREEN == 3\n"
        "  float2 cc = n * 2.0 - 1.0;\n"
        "  cc *= 1.0 + float2(0.045, 0.06) * (cc.yx * cc.yx);\n"
        "  n = cc * 0.5 + 0.5;\n"
        "  float2 edge = saturate((0.5 - abs(n - 0.5)) * float2(80.0, 60.0));\n"
        "  if (edge.x * edge.y <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);\n"
        "#endif\n"
        "  float2 uv = prm3.xy + n * (prm.xy - prm3.xy);\n"
        "#if SCREEN == 2 || SCREEN == 3\n"
        "  float lines = prm2.x;\n"
        "  float y = n.y * lines - 0.5;\n"
        "  float y0 = floor(y), f = y - y0;\n"
        "  float2 px = float2((prm.x - prm3.x) / prm.z * 0.5, 0.0);\n"
        "  float2 uA = float2(uv.x, prm3.y + (y0 + 0.5) / lines * (prm.y - prm3.y));\n"
        "  float2 uB = float2(uv.x, prm3.y + (y0 + 1.5) / lines * (prm.y - prm3.y));\n"
        "  float3 cA = 0.25 * (tap(uA - px) + tap(uA + px)) + 0.5 * tap(uA);\n"
        "  float3 cB = 0.25 * (tap(uB - px) + tap(uB + px)) + 0.5 * tap(uB);\n"
        "  float kA = lerp(18.0, 6.0, luma(cA)), kB = lerp(18.0, 6.0, luma(cB));\n"
        "  float3 c = cA * exp(-f * f * kA) + cB * exp(-(1.0 - f) * (1.0 - f) * kB);\n"
        "  float3 glow = 0.25 * (tap(uv + float2(4.0, 0.0) * rcp.xy) + tap(uv - float2(4.0, 0.0) * rcp.xy) + tap(uv + float2(0.0, 4.0) * rcp.xy) + tap(uv - float2(0.0, 4.0) * rcp.xy));\n"
        "  c = c * 1.3 + glow * 0.12;\n"
        "#if SCREEN == 3\n"
        "  float2 v = n * (1.0 - n);\n"
        "  c *= pow(saturate(v.x * v.y * 24.0), 0.18) * edge.x * edge.y;\n"
        "#endif\n"
        "#elif SCREEN == 1\n"
        "  float3 c = picture(uv);\n"
        "  float d = frac(n.y * prm2.x) - 0.5;\n"
        "  c *= exp(-d * d * lerp(10.0, 4.0, luma(c))) * 1.3;\n"
        "#elif SCREEN == 5\n"
        "  float3 c = picture(uv);\n"
        "  float d = frac(n.y * prm2.x) - 0.5;\n"
        "  c *= lerp(0.78, 1.08, exp(-d * d * 8.0));\n"
        "#elif SCREEN == 4\n"
        "  float3 c = picture(uv);\n"
        "  float2 g = frac(n * prm.zw);\n"
        "  float2 gap = smoothstep(0.0, 0.18, g) * smoothstep(1.0, 0.82, g);\n"
        "  c *= lerp(0.55, 1.08, gap.x * gap.y);\n"
        "#else\n"
        "  float3 c = picture(uv);\n"
        "#endif\n"
        "  return float4(pow(saturate(c), prm2.yyy), 1.0);\n"
        "}\n";
    x->psDisplay[key] = compile_ps(x->dev, src.c_str());
    if (!x->psDisplay[key]) CX_WARN("[xgx] display pass %02X did not compile: plain picture", key);
    return x->psDisplay[key];
}

static const char s_psFallbackSource[] =
    "float4 main(float4 c0 : COLOR0) : COLOR0 { return c0; }\n";

int g_gxShaderAsync = 1;

static void *poll_shader(XbGx *x, ShaderRef *r, int vs, const char *src)
{
    const void *code;
    u32 size;
    int st = xb_ss_get(x->store, r->key, vs, src, &code, &size);
    if (st == 1)
    {
        if (vs) x->dev->CreateVertexShader((const DWORD *)code, (IDirect3DVertexShader9 **)&r->sh);
        else x->dev->CreatePixelShader((const DWORD *)code, (IDirect3DPixelShader9 **)&r->sh);
        r->state = r->sh ? 1 : -1;
    }
    else if (st < 0)
        r->state = -1;
    if (r->state < 0) x->stats.shaderFails++;
    return r->state == 1 ? r->sh : NULL;
}

static IDirect3DPixelShader9 *get_ps(XbGx *x, const CxGxPipe *p)
{
    XbGx::PsSlot *slot = &x->psCache[(u32)(p->psHash ^ (p->psHash >> 32)) & 63];
    std::map<u64, ShaderRef>::iterator it;
    ShaderRef *r;
    if (slot->ps && slot->hash == p->psHash) return slot->ps;
    it = x->shaders.find(p->psHash);
    if (it != x->shaders.end())
    {
        r = &it->second;
        if (r->state == 1)
        {
            slot->hash = p->psHash;
            slot->ps = (IDirect3DPixelShader9 *)r->sh;
            return slot->ps;
        }
        if (r->state < 0) return x->psFallback;
        poll_shader(x, r, 0, NULL);
        return r->state < 0 ? x->psFallback : (IDirect3DPixelShader9 *)r->sh;
    }
    r = &x->shaders[p->psHash];
    r->sh = NULL;
    r->state = 0;
    x->stats.shaderCompiles++;
    if (!cx_gx_ps_source(p, x->src, sizeof(x->src)))
    {
        CX_ERROR("[xgx] pixel shader %016llX: source too long", (unsigned long long)p->psHash);
        r->state = -1;
        return x->psFallback;
    }
    r->key = xb_ss_key(x->src, 0);
    poll_shader(x, r, 0, x->src);
    return r->state < 0 ? x->psFallback : (IDirect3DPixelShader9 *)r->sh;
}

static void invalidate_states(XbGx *x)
{
    x->rsCull = x->rsZEnable = x->rsZFunc = x->rsZWrite = 0xFFFFFFFFu;
    x->rsBlend = x->rsSrc = x->rsDst = x->rsOp = x->rsWrite = x->rsWrite1 = 0xFFFFFFFFu;
    x->rsSepAlpha = 0xFFFFFFFFu;
    x->scissor.left = x->scissor.top = x->scissor.right = x->scissor.bottom = -1;
    x->curPs = NULL;
    x->curVs = NULL;
    x->curDecl = NULL;
    for (u32 m = 0; m < 8; m++) x->bound[m].valid = 0;
}

static void set_rs(XbGx *x, DWORD *cache, D3DRENDERSTATETYPE rs, DWORD v)
{
    if (*cache == v) return;
    *cache = v;
    x->dev->SetRenderState(rs, v);
}

static void bind_efb(XbGx *x)
{
    D3DVIEWPORT9 vp;
    if (x->efbBound) return;
    x->dev->SetRenderTarget(0, x->efbColor);
    x->dev->SetRenderTarget(1, x->efbZColor);
    x->dev->SetDepthStencilSurface(x->efbDepth);
    vp.X = vp.Y = 0;
    vp.Width = CX_EFB_W;
    vp.Height = CX_EFB_H;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    x->dev->SetViewport(&vp);
    x->dev->SetRenderState(D3DRS_HALFPIXELOFFSET, TRUE);
    x->dev->SetRenderState(D3DRS_HIZENABLE, D3DHIZ_DISABLE);
    x->dev->SetRenderState(D3DRS_HIZWRITEENABLE, D3DHIZ_DISABLE);
    x->dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    x->dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    invalidate_states(x);
    x->efbBound = 1;
}

static void apply_states(XbGx *x, const CxGxPipe *p)
{
    static const DWORD srcF[8] = { D3DBLEND_ZERO, D3DBLEND_ONE, D3DBLEND_DESTCOLOR, D3DBLEND_INVDESTCOLOR,
                                   D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLEND_DESTALPHA, D3DBLEND_INVDESTALPHA };
    static const DWORD dstF[8] = { D3DBLEND_ZERO, D3DBLEND_ONE, D3DBLEND_SRCCOLOR, D3DBLEND_INVSRCCOLOR,
                                   D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLEND_DESTALPHA, D3DBLEND_INVDESTALPHA };
    static const DWORD zFunc[8] = { D3DCMP_NEVER, D3DCMP_LESS, D3DCMP_EQUAL, D3DCMP_LESSEQUAL,
                                    D3DCMP_GREATER, D3DCMP_NOTEQUAL, D3DCMP_GREATEREQUAL, D3DCMP_ALWAYS };
    u32 bm = p->blendMode, z = p->zMode;
    DWORD blend = FALSE, src = D3DBLEND_ONE, dst = D3DBLEND_ZERO, op = D3DBLENDOP_ADD, write = 0;
    RECT r;
    set_rs(x, &x->rsCull, D3DRS_CULLMODE, p->cull == 1 ? D3DCULL_CCW : p->cull == 2 ? D3DCULL_CW : D3DCULL_NONE);
    set_rs(x, &x->rsZEnable, D3DRS_ZENABLE, (z & 1) || (g_gxDebug & 4) ? D3DZB_TRUE : D3DZB_FALSE);
    set_rs(x, &x->rsZFunc, D3DRS_ZFUNC, (z & 1) && !(g_gxDebug & 1) ? zFunc[(z >> 1) & 7] : D3DCMP_ALWAYS);
    set_rs(x, &x->rsZWrite, D3DRS_ZWRITEENABLE, (z & 1) && ((z >> 4) & 1));
    if (bm & 1)
    {
        blend = TRUE;
        if ((bm >> 11) & 1) op = D3DBLENDOP_REVSUBTRACT, src = D3DBLEND_ONE, dst = D3DBLEND_ONE;
        else src = srcF[(bm >> 8) & 7], dst = dstF[(bm >> 5) & 7];
    }
    else if ((bm >> 1) & 1)
    {
        static const DWORD lsrc[16] = { D3DBLEND_ZERO, D3DBLEND_DESTCOLOR, D3DBLEND_ONE, D3DBLEND_ONE,
                                        D3DBLEND_DESTCOLOR, D3DBLEND_ZERO, D3DBLEND_INVDESTCOLOR, D3DBLEND_INVDESTCOLOR,
                                        D3DBLEND_INVSRCCOLOR, D3DBLEND_INVSRCCOLOR, D3DBLEND_INVDESTCOLOR, D3DBLEND_ONE,
                                        D3DBLEND_INVSRCCOLOR, D3DBLEND_INVSRCCOLOR, D3DBLEND_INVDESTCOLOR, D3DBLEND_ONE };
        static const DWORD ldst[16] = { D3DBLEND_ZERO, D3DBLEND_ZERO, D3DBLEND_INVSRCCOLOR, D3DBLEND_ZERO,
                                        D3DBLEND_INVSRCCOLOR, D3DBLEND_ONE, D3DBLEND_INVSRCCOLOR, D3DBLEND_ONE,
                                        D3DBLEND_INVDESTCOLOR, D3DBLEND_SRCCOLOR, D3DBLEND_INVDESTCOLOR, D3DBLEND_INVDESTCOLOR,
                                        D3DBLEND_INVSRCCOLOR, D3DBLEND_ONE, D3DBLEND_INVSRCCOLOR, D3DBLEND_ONE };
        u32 lop = (bm >> 12) & 15;
        if (lop == 0) blend = TRUE, src = D3DBLEND_ZERO, dst = D3DBLEND_ZERO;
        else if (lop == 5) blend = TRUE, src = D3DBLEND_ZERO, dst = D3DBLEND_ONE;
        else if (g_gxLogicBlend && lop != 3) blend = TRUE, src = lsrc[lop], dst = ldst[lop];
    }
    set_rs(x, &x->rsBlend, D3DRS_ALPHABLENDENABLE, blend);
    {
        DWORD sep = blend && p->dstAlphaOn ? p->dstAlphaOn : 0;
        if (x->rsSepAlpha != sep)
        {
            x->rsSepAlpha = sep;
            x->dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, sep ? TRUE : FALSE);
            if (sep)
            {
                x->dev->SetRenderState(D3DRS_SRCBLENDALPHA, sep == 1 ? D3DBLEND_ONE : D3DBLEND_ZERO);
                x->dev->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_ZERO);
                x->dev->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
            }
            if (blend && !g_gxZBlendOld)
            {
                D3DBLENDSTATE plain;
                plain.SrcBlend = D3DBLEND_ONE;
                plain.BlendOp = D3DBLENDOP_ADD;
                plain.DestBlend = D3DBLEND_ZERO;
                plain.SrcBlendAlpha = D3DBLEND_ONE;
                plain.BlendOpAlpha = D3DBLENDOP_ADD;
                plain.DestBlendAlpha = D3DBLEND_ZERO;
                x->dev->SetBlendState(1, plain);
            }
        }
    }
    if (blend && (x->rsSrc != src || x->rsDst != dst || x->rsOp != op))
    {
        D3DBLENDSTATE plain;
        set_rs(x, &x->rsSrc, D3DRS_SRCBLEND, src);
        set_rs(x, &x->rsDst, D3DRS_DESTBLEND, dst);
        set_rs(x, &x->rsOp, D3DRS_BLENDOP, op);
        plain.SrcBlend = D3DBLEND_ONE;
        plain.BlendOp = D3DBLENDOP_ADD;
        plain.DestBlend = D3DBLEND_ZERO;
        plain.SrcBlendAlpha = D3DBLEND_ONE;
        plain.BlendOpAlpha = D3DBLENDOP_ADD;
        plain.DestBlendAlpha = D3DBLEND_ZERO;
        if (!g_gxZBlendOld) x->dev->SetBlendState(1, plain);
    }
    if ((bm >> 3) & 1) write |= D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE;
    if (((bm >> 4) & 1) && p->pixelFmt == 1) write |= D3DCOLORWRITEENABLE_ALPHA;
    set_rs(x, &x->rsWrite, D3DRS_COLORWRITEENABLE, write);
    set_rs(x, &x->rsWrite1, D3DRS_COLORWRITEENABLE1,
           (z & 1) && ((z >> 4) & 1) && (!blend || !g_gxZBlendOld) && (p->genMode & 15) < 8 ? 0xF : 0);
    r.left = p->scissor[0] < 0 ? 0 : p->scissor[0];
    r.top = p->scissor[1] < 0 ? 0 : p->scissor[1];
    r.right = p->scissor[2] + 1 > CX_EFB_W ? CX_EFB_W : p->scissor[2] + 1;
    r.bottom = p->scissor[3] + 1 > CX_EFB_H ? CX_EFB_H : p->scissor[3] + 1;
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    if (g_gxNoPix)
    {
        r.right = r.left + 1;
        r.bottom = r.top + 1;
    }
    if (!cx_same_words(&r, &x->scissor, sizeof(r)))
    {
        x->scissor = r;
        x->dev->SetScissorRect(&r);
    }
}

static void retire(XbGx *x, IDirect3DTexture9 *t)
{
    D3DSURFACE_DESC d;
    if (!t) return;
    x->garbage.push_back(t);
    if (SUCCEEDED(t->GetLevelDesc(0, &d))) x->garbageBytes += d.Width * d.Height * 4;
}

static IDirect3DTexture9 *upload(XbGx *x, const CxGxTex *t, int tiled = 0)
{
    IDirect3DTexture9 *tex = NULL;
    D3DLOCKED_RECT lr;
    u32 y, w = t->width, h = t->height, levels = tiled ? 1 : cx_gx_tex_levels(t), n;
    u64 d0 = now();
    if (x->decodeBuf.size() < w * h) x->decodeBuf.resize(w * h);
    if (FAILED(x->dev->CreateTexture(w, h, levels, 0, tiled ? D3DFMT_A8R8G8B8 : D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &tex, NULL)) || !tex)
        return NULL;
    for (n = 0; n < levels; n++)
    {
        CxGxTex l;
        cx_gx_tex_level(t, n, &l);
        cx_gx_tex_decode(&l, &x->decodeBuf[0], l.width);
        if (SUCCEEDED(tex->LockRect(n, &lr, NULL, 0)))
        {
            if (tiled) XGTileSurface(lr.pBits, l.width, l.height, NULL, &x->decodeBuf[0], l.width * 4, NULL, 4);
            else
                for (y = 0; y < l.height; y++) memcpy((u8 *)lr.pBits + y * lr.Pitch, &x->decodeBuf[y * l.width], l.width * 4);
            tex->UnlockRect(n);
        }
    }
    x->stats.textureUploads++;
    x->stats.tDecode += now() - d0;
    return tex;
}

static u64 tex_key(XbGx *x, const CxGxTex *t)
{
    u64 k = ((u64)t->addr << 32) ^ ((u64)t->format << 24) ^ ((u64)t->width << 12) ^ t->height ^ ((u64)cx_gx_tex_levels(t) << 56);
    if (t->format >= 8 && t->format <= 10)
        k ^= (((u64)(uintptr_t)t->tlut + ((u64)cx_gx_tlut_hash(x->sys->gx, t->tlut) << 20)) * 0x9E3779B97F4A7C15ull) ^ ((u64)t->tlutFormat << 60);
    if (t->tmem) k ^= (u64)t->tmem * 0xC2B2AE3D27D4EB4Full;
    return k;
}

static void tex_refresh(XbGx *x, TexEntry *e, const CxGxTex *t)
{
    int changed, force = e->gen != g_cxTexWriteGen;
    x->stats.textureCacheRefreshes++;
    u64 h = 0, q = 0;
    e->checked = x->frame;
    e->inval = t->inval;
    e->gen = g_cxTexWriteGen;
    if (g_gxTexQuick)
    {
        q = cx_gx_tex_hash_quick(t, g_gxTexQuick);
        changed = q != e->quick;
        if (!changed && (!((x->frame + (t->addr >> 5)) & 15) || force))
        {
            h = cx_gx_tex_hash(t);
            changed = h != e->hash;
        }
    }
    else
    {
        h = cx_gx_tex_hash(t);
        changed = h != e->hash;
    }
    if (changed)
    {
        u64 tu = now();
        IDirect3DTexture9 *n = upload(x, t, e->tiled);
        slow_check(tu, "texture update", t->width, t->height);
        if (n)
        {
            retire(x, e->tex);
            e->tex = n;
            x->stats.textureCacheUpdates++;
        }
        e->hash = h ? h : cx_gx_tex_hash(t);
        e->quick = g_gxTexQuick ? (q ? q : cx_gx_tex_hash_quick(t, g_gxTexQuick)) : 0;
    }
}

static IDirect3DTexture9 *get_texture(XbGx *x, const CxGxTex *t, float *map)
{
    u32 i, best = COPY_SLOTS;
    if (t->tmem)
        for (i = 0; i < PRE_SLOTS; i++)
        {
            PreSlot *ps = &x->pre[i];
            if (ps->line != t->tmem || !ps->tex) continue;
            ps->stamp = ++x->preStamp;
            map[0] = 1.0f / (float)ps->texW;
            map[1] = 1.0f / (float)ps->texH;
            map[2] = map[3] = 0.0f;
            x->stats.efbCopyHits++;
            return ps->tex;
        }
    for (i = 0; i < COPY_SLOTS; i++)
    {
        const CopySlot *c = &x->copies[i];
        if (c->valid && c->addr == t->addr && (best == COPY_SLOTS || c->made >= x->copies[best].made)) best = i;
    }
    if (best < COPY_SLOTS)
    {
        const CopySlot *c = &x->copies[best];
        x->copies[best].used = x->xfbCopies;
        x->copies[best].usedVi = cpu_frames(x);
        map[0] = 1.0f / (float)c->texW;
        map[1] = 1.0f / (float)c->texH;
        map[2] = map[3] = 0.0f;
        x->stats.efbCopyHits++;
        {
            static u32 logged[64], nLogged;
            u32 k;
            for (k = 0; k < nLogged && logged[k] != t->addr; k++) {}
            if (k == nLogged && nLogged < 64)
            {
                logged[nLogged++] = t->addr;
                CX_INFO("[xgx] texture %08X %ux%u f%u read from the EFB copy %ux%u made at frame %u (now %u)", t->addr, t->width,
                        t->height, t->format, c->w, c->h, c->made, x->frame);
            }
        }
        if (g_gxCopyWhite) return x->dummy;
        return c->tex;
    }
    map[0] = 1.0f / (float)t->width;
    map[1] = 1.0f / (float)t->height;
    map[2] = map[3] = 0.0f;
    {
        u64 key = tex_key(x, t);
        TexEntry *e = NULL;
        if (g_gxTexCacheFast && x->lastTextureEntry && x->lastTextureKey == key)
        {
            e = x->lastTextureEntry;
            x->stats.textureCacheFastHits++;
        }
        else
        {
            std::map<u64, TexEntry>::iterator it = x->textures.find(key);
            if (it != x->textures.end())
            {
                e = &it->second;
                x->lastTextureKey = key;
                x->lastTextureEntry = e;
            }
        }
        if (e)
        {
            x->stats.textureCacheHits++;
            e->used = x->frame;
            if (e->checked != x->frame || e->inval != t->inval) tex_refresh(x, e, t);
            return e->tex;
        }
        x->stats.textureCacheMisses++;
        {
            TexEntry eNew;
            u64 tu = now();
            eNew.tex = upload(x, t);
            slow_check(tu, "texture upload", t->width, t->height);
            if (!eNew.tex) return x->dummy;
            eNew.hash = cx_gx_tex_hash(t);
            eNew.quick = g_gxTexQuick ? cx_gx_tex_hash_quick(t, g_gxTexQuick) : 0;
            eNew.checked = eNew.used = x->frame;
            eNew.gen = g_cxTexWriteGen;
            eNew.inval = t->inval;
            eNew.src = *t;
            eNew.tiled = 0;
            std::map<u64, TexEntry>::iterator inserted = x->textures.insert(std::make_pair(key, eNew)).first;
            x->lastTextureKey = key;
            x->lastTextureEntry = &inserted->second;
            x->stats.textureCacheEntries = (u32)x->textures.size();
            return inserted->second.tex;
        }
    }
}

static void bind_maps(XbGx *x, const CxGxPipe *p, float (*c)[4])
{
    static const DWORD wrap[4] = { D3DTADDRESS_CLAMP, D3DTADDRESS_WRAP, D3DTADDRESS_MIRROR, D3DTADDRESS_WRAP };
    u32 m, indMaps = 0, nInd = (p->genMode >> 16) & 7, nStages = ((p->genMode >> 10) & 15) + 1;
    u64 t0 = now();
    if (nInd > 4) nInd = 4;
    for (m = 0; m < nInd; m++) indMaps |= 1u << ((p->indRef >> (6 * m)) & 7);
    for (m = 0; m < nStages && nInd; m++)
    {
        u32 order = p->tref[m / 2] >> (12 * (m & 1));
        if (p->tevInd[m] && ((order >> 6) & 1)) indMaps |= 1u << (order & 7);
    }
    for (m = 0; m < 8; m++)
    {
        const CxGxTex *t = &p->tex[m];
        IDirect3DTexture9 *tex;
        if (!(p->texUsed & (1u << m)))
        {
            c[20 + m][0] = c[20 + m][1] = 1.0f;
            c[20 + m][2] = c[20 + m][3] = 0.0f;
            continue;
        }
        {
            XbGx::Bound *b = &x->bound[m];
            u64 key = tex_key(x, t);
            u32 tf = (indMaps & (1u << m)) ? 0 : (u32)s_view.texFilter;
            u32 magLin = tf == 1 ? 0 : tf == 2 ? 1 : (t->linear ? 1 : 0), minLin = tf == 1 ? 0 : tf == 2 ? 1 : (t->minFilter >= 4 ? 1 : 0);
            u32 mip = cx_gx_tex_levels(t) > 1 ? (t->minFilter & 3) : 0, minLevel = (u32)t->minLod;
            s32 bias = (s32)(t->lodBias * 32.0f);
            u32 samp = (t->wrapS & 3) | (t->wrapT & 3) << 2 | magLin << 4 | minLin << 5 | mip << 6 | (minLevel & 15) << 8 | ((u32)bias & 0xFF) << 12;
            if (b->valid && b->key == key && b->frame == x->frame && b->copyGen == x->copyGen)
            {
                memcpy(c[20 + m], b->map, sizeof(b->map));
                tex = b->tex;
            }
            else
            {
                tex = get_texture(x, t, c[20 + m]);
                if (!tex) tex = x->dummy;
                if (!b->valid || tex != b->tex) x->dev->SetTexture(m, tex);
                if (!b->valid) b->sampler = ~0u;
                b->key = key;
                b->frame = x->frame;
                b->copyGen = x->copyGen;
                memcpy(b->map, c[20 + m], sizeof(b->map));
                b->tex = tex;
                b->valid = 1;
            }
            if (b->sampler != samp)
            {
                x->dev->SetSamplerState(m, D3DSAMP_ADDRESSU, wrap[t->wrapS & 3]);
                x->dev->SetSamplerState(m, D3DSAMP_ADDRESSV, wrap[t->wrapT & 3]);
                x->dev->SetSamplerState(m, D3DSAMP_MAGFILTER, magLin ? D3DTEXF_LINEAR : D3DTEXF_POINT);
                x->dev->SetSamplerState(m, D3DSAMP_MINFILTER, minLin ? D3DTEXF_LINEAR : D3DTEXF_POINT);
                x->dev->SetSamplerState(m, D3DSAMP_MIPFILTER, mip == 2 ? D3DTEXF_LINEAR : mip == 1 ? D3DTEXF_POINT : D3DTEXF_NONE);
                {
                    float fb = mip ? t->lodBias : 0.0f;
                    x->dev->SetSamplerState(m, D3DSAMP_MAXMIPLEVEL, mip ? minLevel : 0);
                    x->dev->SetSamplerState(m, D3DSAMP_MIPMAPLODBIAS, *(DWORD *)&fb);
                }
                b->sampler = samp;
            }
        }
    }
    x->stats.tTexture += now() - t0;
}

static void set_vs(XbGx *x, IDirect3DVertexShader9 *vs, IDirect3DVertexDeclaration9 *decl)
{
    if (decl != x->curDecl)
    {
        x->dev->SetVertexDeclaration(decl);
        x->curDecl = decl;
    }
    if (vs != x->curVs)
    {
        x->dev->SetVertexShader(vs);
        x->curVs = vs;
    }
}

int g_gxLogFrame = -1;

static void log_pipe(XbGx *x, const CxGxPipe *p, float (*c)[4])
{
    u32 m, i, stages = ((p->genMode >> 10) & 15) + 1;
    char line[1024];
    int n = _snprintf(line, sizeof(line), "[gxlog] #%u cull %u scissor %d,%d-%d,%d gen %06X z %X ztex %X blend %04X fmt %u tref %06X %06X", s_frameBatch, p->cull,
                      p->scissor[0], p->scissor[1], p->scissor[2], p->scissor[3], p->genMode, p->zMode & 0x1F, p->zTex,
                      p->blendMode & 0xFFFF, p->pixelFmt, p->tref[0], p->tref[1]);
    for (i = 0; i < stages && i < 4 && n > 0 && n < 900; i++) n += _snprintf(line + n, sizeof(line) - n, " s%u %06X/%06X", i, p->tevColor[i], p->tevAlpha[i]);
    for (m = 0; m < 8 && n > 0 && n < 900; m++)
        if (p->texUsed & (1u << m))
            n += _snprintf(line + n, sizeof(line) - n, " t%u %08X %ux%u f%u tl%u w%u%u map %.4g,%.4g", m, p->tex[m].addr, p->tex[m].width,
                           p->tex[m].height, p->tex[m].format, p->tex[m].tlutFormat, p->tex[m].wrapS, p->tex[m].wrapT, c[20 + m][0], c[20 + m][1]);
    CX_INFO("%s", line);
    if ((p->genMode >> 19) & 1)
        CX_INFO("[gxlog]   z freeze plane: dz/dx %.6g dz/dy %.6g z(0,0) %.9g (z at 320,240: %.9g)", p->zSlope[0], p->zSlope[1], p->zSlope[2],
                p->zSlope[2] + 320.0f * p->zSlope[0] + 240.0f * p->zSlope[1]);
    {
        const u32 *xf = x->sys->gx->xf;
        u32 used = 0, l;
        for (i = 0; i < 4; i++)
        {
            u32 cc = xf[0x100E + i];
            if (cc & 2) used |= ((cc >> 2) & 15) | (((cc >> 11) & 15) << 4);
        }
        n = _snprintf(line, sizeof(line), "[gxlog]   chan amb %08X %08X mat %08X %08X ctrl %04X %04X %04X %04X nchan %u lights",
                      xf[0x100A], xf[0x100B], xf[0x100C], xf[0x100D], xf[0x100E] & 0x7FFF, xf[0x100F] & 0x7FFF,
                      xf[0x1010] & 0x7FFF, xf[0x1011] & 0x7FFF, xf[0x1009] & 3);
        for (l = 0; l < 8 && n > 0 && n < 900; l++)
            if (used & (1u << l))
                n += _snprintf(line + n, sizeof(line) - n, " L%u %08X", l, xf[0x0600 + 16 * l + 3]);
        CX_INFO("%s", line);
    }
    {
        static u32 dumped[256], nDumped;
        for (m = 0; m < 8; m++)
        {
            const CxGxTex *t = &p->tex[m];
            u32 k;
            if (!(p->texUsed & (1u << m)) || nDumped >= 256) continue;
            for (k = 0; k < nDumped && dumped[k] != t->addr; k++) {}
            if (k < nDumped) continue;
            dumped[nDumped++] = t->addr;
            {
                std::vector<u32> buf(t->width * t->height);
                char path[64];
                FILE *f;
                cx_gx_tex_decode(t, &buf[0], t->width);
                char nm[32];
                _snprintf(nm, sizeof(nm), "gxdump\\gx_%08X.bin", t->addr);
                nm[sizeof(nm) - 1] = 0;
                CachePath(path, sizeof(path), nm);
                f = fopen(path, "wb");
                if (f)
                {
                    fwrite(&buf[0], 4, buf.size(), f);
                    fwrite(t->tlut, 1, 512, f);
                    fclose(f);
                }
                CX_INFO("[gxlog]   t%u %08X tlut at TMEM %05X written to %s", m, t->addr, (u32)(t->tlut - x->sys->gx->tmem), path);
            }
        }
    }
    CX_INFO("[gxlog]   k0 %.3f %.3f %.3f %.3f k1 %.3f %.3f %.3f %.3f reg0 %.3f %.3f %.3f %.3f su0 %g %g su1 %g %g", p->konst[0][0],
            p->konst[0][1], p->konst[0][2], p->konst[0][3], p->konst[1][0], p->konst[1][1], p->konst[1][2], p->konst[1][3],
            p->tevReg[0][0], p->tevReg[0][1], p->tevReg[0][2], p->tevReg[0][3], p->su[0][0], p->su[0][1], p->su[1][0], p->su[1][1]);
    if (g_gxLogBatch && s_frameBatch == (u32)g_gxLogBatch)
    {
        static char src[16384];
        u32 r, len = cx_gx_ps_source(p, src, sizeof(src));
        char *q = src, *e;
        for (r = 0; r < NUM_PS_CONSTANTS; r++) CX_INFO("[gxlog]   ps c%u: %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3]);
        CX_INFO("[gxlog]   ksel %08X %08X %08X %08X swap/ind see source (%u chars)", p->ksel[0], p->ksel[1], p->ksel[2], p->ksel[3], len);
        while (len && (e = strchr(q, 10)) != NULL)
        {
            *e = 0;
            CX_INFO("[ps] %s", q);
            q = e + 1;
        }
    }
}

static void log_vs(XbGx *x, const CxGxVsDraw *d)
{
    const CxGxVsKey *k = d->key;
    const float (*c)[4] = d->consts;
    CX_INFO("[gxlog]   vs inputs %04X chans %u texgens %u ctrl c0 %04X a0 %04X c1 %04X a1 %04X mat0 %.2f %.2f %.2f %.2f amb0 %.2f %.2f %.2f %.2f "
            "light0 col %.2f %.2f %.2f",
            k->inputs, k->numChan, k->numTexGen, k->color[0], k->alpha[0], k->color[1], k->alpha[1], c[160][0], c[160][1], c[160][2],
            c[160][3], c[162][0], c[162][1], c[162][2], c[162][3], c[96][0], c[96][1], c[96][2]);
    (void)x;
}

static int log_active(XbGx *x)
{
    int on = g_gxLogFrame >= 0 && x->sys->frames - (u64)g_gxLogFrame < 4;
    g_cxGxLogDraws = on && g_gxLogBatch;
    return on;
}

static void log_gpu_time(XbGx *x, u32 vertices, const void *v = NULL, u32 stride = 0)
{
    static u64 last;
    u64 t0 = now();
    double ms;
    if (!log_active(x)) return;
    x->dev->BlockUntilIdle();
    ms = (double)(now() - t0) / 50000.0;
    CX_INFO("[gxlog]   %u vertices: GPU %.3f ms (CPU before it %.3f ms)", vertices, ms,
            last ? (double)(t0 - last) / 50000.0 : 0.0);
    if ((ms > 1.0 || (g_gxLogBatch && s_frameBatch == (u32)g_gxLogBatch)) && v && stride)
    {
        u32 i;
        float (*c)[4] = x->logC;
        u32 r, pn;
        for (i = 0; i < vertices && i < (g_gxLogBatch && s_frameBatch == (u32)g_gxLogBatch ? 2048u : 4u); i++)
        {
            const u32 *w = (const u32 *)((const u8 *)v + i * stride);
            CX_INFO("[gxlog]     v%u: %08X %08X %08X %08X", i, w[0], w[1], w[2], w[3]);
        }
        CX_INFO("[gxlog]     stride %u, key inputs %X; dec %g %g %g %g * %g %g %g %g", stride, x->vsKey ? (u32)x->vsKeyCopy.inputs : 0u,
                c[176][0], c[176][1], c[176][2], c[176][3], c[177][0], c[177][1], c[177][2], c[177][3]);
        CX_INFO("[gxlog]     key (rtkeydiff=1): ortho %u, pn index %u, texgens %u", (u32)x->vsKeyCopy.projOrtho,
                (u32)x->vsKeyCopy.pnIdx, (u32)x->vsKeyCopy.numTexGen);
        for (r = 164; r <= 168; r++) CX_INFO("[gxlog]     c%u: %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3]);
        pn = (u32)c[168][0];
        for (r = pn; r < pn + 3 && r < 64; r++) CX_INFO("[gxlog]     c%u: %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3]);
        if (g_gxLogBatch && s_frameBatch == (u32)g_gxLogBatch && x->vsKey)
        {
            u32 t, w;
            CX_INFO("[gxlog]     dual texgens %u, normalize mask %X", (u32)x->vsKeyCopy.dualTex, (u32)x->vsKeyCopy.postNormalize);
            for (t = 0; t < x->vsKeyCopy.numTexGen; t++)
            {
                u32 m = (u32)c[168 + (t + 1) / 4][(t + 1) & 3];
                CX_INFO("[gxlog]     texgen %u: info %05X, matrix row %u", t, (u32)x->vsKeyCopy.texInfo[t], m);
                for (r = m; r < m + 3 && r < 64; r++) CX_INFO("[gxlog]       c%u: %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3]);
                for (r = 136 + 3 * t; r < 139 + 3 * t; r++) CX_INFO("[gxlog]       post c%u: %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3]);
            }
            for (i = 0; i < vertices && i < 6; i++)
                for (w = 0; w + 4 <= stride / 4; w += 4)
                {
                    const u32 *q = (const u32 *)((const u8 *)v + i * stride) + w;
                    CX_INFO("[gxlog]     v%u +%u: %08X %08X %08X %08X", i, w * 4, q[0], q[1], q[2], q[3]);
                }
            for (r = 176; r < 204; r += 2)
                CX_INFO("[gxlog]     dec c%u: %g %g %g %g * %g %g %g %g", r, c[r][0], c[r][1], c[r][2], c[r][3], c[r + 1][0], c[r + 1][1], c[r + 1][2], c[r + 1][3]);
        }
    }
    last = now();
}

static int setup_pixels(XbGx *x, const CxGxPipe *p)
{
    float c[NUM_PS_CONSTANTS][4];
    IDirect3DPixelShader9 *ps;
    u32 k;
    u64 ts = now();
    ++s_frameBatch;
    if ((g_gxBatchMax && s_frameBatch > (u32)g_gxBatchMax) || (u32)g_gxBatchSkip == s_frameBatch) return 0;
    if (g_gxSkipTex)
    {
        for (k = 0; k < 8; k++)
            if (((p->texUsed >> k) & 1) && p->tex[k].addr == g_gxSkipTex) return 0;
    }
    if (g_gxOnePs && s_onePs) ps = s_onePs;
    else
    {
        ps = get_ps(x, p);
        if (g_gxOnePs) s_onePs = ps;
    }
    slow_check(ts, "pixel shader", (u32)(p->psHash >> 32), (u32)p->psHash);
    if (!ps)
    {
        x->skipped++;
        return 0;
    }
    if (ps != x->curPs)
    {
        x->dev->SetPixelShader(ps);
        x->curPs = ps;
    }
    memcpy(c[0], p->tevReg, sizeof(p->tevReg));
    memcpy(c[4], p->konst, sizeof(p->konst));
    c[8][0] = p->alphaRef[0];
    c[8][1] = p->alphaRef[1];
    c[8][2] = p->zSlope[2];
    c[8][3] = 0.0f;
    memcpy(c[9], p->fog, sizeof(p->fog));
    memcpy(c[10], p->fogColor, sizeof(p->fogColor));
    c[11][0] = p->dstAlpha;
    c[11][1] = p->zTexBias;
    c[11][2] = p->zSlope[0];
    c[11][3] = p->zSlope[1];
    memcpy(c[28], p->indMtx, sizeof(p->indMtx));
    for (k = 0; k < 8; k++)
    {
        c[12 + k][0] = p->su[k][0];
        c[12 + k][1] = p->su[k][1];
        c[12 + k][2] = c[12 + k][3] = 0.0f;
    }
    bind_maps(x, p, c);
    if (g_gxNoConst && x->psShadowOk) {}
    else if (g_gxPsDiff && x->psShadowOk)
    {
        u32 i = 0;
        while (i < NUM_PS_CONSTANTS)
        {
            u32 e;
            if (cx_same_words(x->psShadow[i], c[i], 16)) { i++; continue; }
            for (e = i + 1; e < NUM_PS_CONSTANTS && !cx_same_words(x->psShadow[e], c[e], 16); e++) {}
            x->dev->SetPixelShaderConstantF(i, c[i], e - i);
            memcpy(x->psShadow[i], c[i], (e - i) * 16);
            i = e;
        }
    }
    else
    {
        x->dev->SetPixelShaderConstantF(0, c[0], NUM_PS_CONSTANTS);
        memcpy(x->psShadow, c, sizeof(x->psShadow));
        x->psShadowOk = 1;
    }
    if (g_cxPsBatchViz)
    {
        float id[4] = { (float)(s_frameBatch & 255) / 255.0f, (float)((s_frameBatch >> 8) & 255) / 255.0f, 1.0f, 1.0f };
        x->dev->SetPixelShaderConstantF(34, id, 1);
    }
    apply_states(x, p);
    if (g_gxLogFrame >= 0 && x->sys->frames - (u64)g_gxLogFrame < 4) log_pipe(x, p, c);
    return 1;
}

static void flush_vs(XbGx *x);

static IDirect3DVertexShader9 *cpu_vs(XbGx *x, IDirect3DPixelShader9 *ps)
{
    std::map<IDirect3DPixelShader9 *, IDirect3DVertexShader9 *>::iterator it = x->vsByPs.find(ps);
    IDirect3DVertexShader9 *vs = NULL;
    DWORD strides[16];
    if (it != x->vsByPs.end()) return it->second;
    if (x->vsCode.empty() || x->vsByPs.size() >= 1024) return x->vs;
    if (FAILED(x->dev->CreateVertexShader(&x->vsCode[0], &vs)) || !vs) return x->vs;
    memset(strides, 0, sizeof(strides));
    strides[0] = sizeof(CxGxVertex);
    vs->Bind(0, x->decl, strides, ps);
    x->vsByPs[ps] = vs;
    return vs;
}

static void draw_now(XbGx *x, const CxGxPipe *p, const CxGxVertex *v, u32 count)
{
    u32 i;
    u64 t0 = now();
    flush_vs(x);
    if (g_gxNoCall >= 2) return;
    bind_efb(x);
    if (setup_pixels(x, p) && (set_vs(x, cpu_vs(x, x->curPs), x->decl), 1))
    for (i = 0; i < count; i += CHUNK_VERTICES)
    {
        u32 n = count - i < CHUNK_VERTICES ? count - i : CHUNK_VERTICES;
        u64 td = now();
        x->dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, n / 3, v + i, sizeof(CxGxVertex));
        slow_check(td, "draw (CPU transform)", n, 0);
        x->stats.drawCalls++;
        log_gpu_time(x, n);
    }
    x->stats.vertices += count;
    x->stats.tDraw += now() - t0;
}

static void flush(XbGx *x)
{
    if (!x->batchN) return;
    draw_now(x, &x->batchPipe, x->batch, x->batchN);
    x->batchN = 0;
}

static IDirect3DVertexShader9 *get_vs(XbGx *x, const CxGxVsKey *k)
{
    std::map<u64, ShaderRef>::iterator it;
    ShaderRef *r;
    if (x->lastVs && x->lastVsHash == k->hash) return x->lastVs;
    it = x->vshaders.find(k->hash);
    if (it != x->vshaders.end())
    {
        r = &it->second;
        if (r->state == 0) poll_shader(x, r, 1, NULL);
        if (r->state != 1) return NULL;
        x->lastVsHash = k->hash;
        x->lastVs = (IDirect3DVertexShader9 *)r->sh;
        return x->lastVs;
    }
    r = &x->vshaders[k->hash];
    r->sh = NULL;
    r->state = 0;
    x->stats.shaderCompiles++;
    if (!cx_gx_vs_source(k, x->src, sizeof(x->src)))
    {
        CX_ERROR("[xgx] vertex shader %016llX: source too long", (unsigned long long)k->hash);
        r->state = -1;
        return NULL;
    }
    r->key = xb_ss_key(x->src, 1);
    return (IDirect3DVertexShader9 *)poll_shader(x, r, 1, x->src);
}

static IDirect3DVertexDeclaration9 *get_decl(XbGx *x, u32 inputs)
{
    std::map<u32, IDirect3DVertexDeclaration9 *>::iterator it = x->vdecls.find(inputs);
    D3DVERTEXELEMENT9 e[18];
    IDirect3DVertexDeclaration9 *d = NULL;
    u32 n = 0, off = 0, k;
#define ELEM(usage, index) do { e[n].Stream = 0; e[n].Offset = (WORD)off; e[n].Type = D3DDECLTYPE_FLOAT4; \
    e[n].Method = D3DDECLMETHOD_DEFAULT; e[n].Usage = (BYTE)(usage); e[n].UsageIndex = (BYTE)(index); n++; off += 16; } while (0)
    if (it != x->vdecls.end()) return it->second;
    ELEM(D3DDECLUSAGE_POSITION, 0);
    if (inputs & CX_VS_NRM) ELEM(D3DDECLUSAGE_NORMAL, 0);
    if (inputs & CX_VS_COL0) ELEM(D3DDECLUSAGE_COLOR, 0);
    if (inputs & CX_VS_COL1) ELEM(D3DDECLUSAGE_COLOR, 1);
    for (k = 0; k < 8; k++)
        if (inputs & (CX_VS_TEX0 << k)) ELEM(D3DDECLUSAGE_TEXCOORD, k);
    if (inputs & CX_VS_TEXIDX)
    {
        ELEM(D3DDECLUSAGE_BLENDINDICES, 0);
        ELEM(D3DDECLUSAGE_BLENDINDICES, 1);
    }
    if (inputs & (CX_VS_POINT | CX_VS_LINE | CX_VS_MIXED)) ELEM(D3DDECLUSAGE_TANGENT, 0);
    if (inputs & (CX_VS_LINE | CX_VS_MIXED)) ELEM(D3DDECLUSAGE_BINORMAL, 0);
#undef ELEM
    e[n].Stream = 0xFF;
    e[n].Offset = 0;
    e[n].Type = D3DDECLTYPE_UNUSED;
    e[n].Method = 0;
    e[n].Usage = 0;
    e[n].UsageIndex = 0;
    x->dev->CreateVertexDeclaration(e, &d);
    x->vdecls[inputs] = d;
    return d;
}

static void draw_indexed_one(XbGx *x, u32 n, u32 ni, const u16 *idx, const void *v, u32 stride)
{
    if (g_gxNoCall) return;
    x->stats.callBytes += n * stride + ni * 2;
    if ((++x->probeCount & 15) == 0)
    {
        if (x->fence)
        {
            x->stats.fenceProbes++;
            if (!x->dev->IsFencePending(x->fence)) x->stats.fenceDone++;
        }
        x->fence = x->dev->InsertFence();
    }
    if (g_gxDrawMode == 1)
    {
        void *pi = NULL, *pv = NULL;
        u64 t0 = now(), t1, t2;
        if (FAILED(x->dev->BeginIndexedVertices(D3DPT_TRIANGLELIST, 0, n, ni, D3DFMT_INDEX16, stride, &pi, &pv)) || !pi || !pv)
            return;
        t1 = now();
        memcpy(pv, v, n * stride);
        memcpy(pi, idx, ni * 2);
        t2 = now();
        x->dev->EndIndexedVertices();
        x->stats.tBegin += t1 - t0;
        x->stats.tFill += t2 - t1;
        x->stats.tEnd += now() - t2;
        return;
    }
    x->dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, n, ni / 3, idx, D3DFMT_INDEX16, v, stride);
}

static u16 s_upIdx[VS_BATCH_INDICES];

static void draw_indexed(XbGx *x, u32 n, u32 ni, const u16 *idx, const void *v, u32 stride)
{
    u32 at = 0, i;
    if (n <= VS_BATCH_VERTICES && ni <= VS_BATCH_INDICES)
    {
        draw_indexed_one(x, n, ni, idx, v, stride);
        return;
    }
    x->stats.upSplits++;
    while (at + 3 <= ni)
    {
        u32 cnt = ni - at < VS_BATCH_INDICES ? ni - at : VS_BATCH_INDICES, lo, hi;
        cnt -= cnt % 3;
        for (;;)
        {
            lo = 0xFFFF; hi = 0;
            for (i = 0; i < cnt; i++)
            {
                u32 k = idx[at + i];
                if (k < lo) lo = k;
                if (k > hi) hi = k;
            }
            if (cnt <= 3 || hi - lo < VS_BATCH_VERTICES) break;
            cnt = (cnt / 2) - (cnt / 2) % 3;
            if (cnt < 3) cnt = 3;
        }
        if (hi >= n) { at += cnt; continue; }
        for (i = 0; i < cnt; i++) s_upIdx[i] = (u16)(idx[at + i] - lo);
        draw_indexed_one(x, hi - lo + 1, cnt, s_upIdx, (const u8 *)v + lo * stride, stride);
        at += cnt;
    }
}

static void ring_wait(IDirect3DDevice9 *dev, DWORD *fences, u32 segSize, u32 from, u32 to)
{
    u32 s;
    for (s = from / segSize; s <= (to - 1) / segSize && s < RING_SEGS; s++)
        if (fences[s])
        {
            if (dev->IsFencePending(fences[s])) dev->BlockOnFence(fences[s]);
            fences[s] = 0;
        }
}

static int ring_room(XbGx *x, u32 bytes, u32 indices)
{
    u32 ev = x->ringHv + bytes, ei = x->ringHi + indices;
    if (ev > RING_V_BYTES || ei > RING_I_COUNT) return 0;
    if (ev > x->ringSafeV)
    {
        u32 seg = RING_V_BYTES / RING_SEGS, to = (ev + seg - 1) / seg * seg;
        ring_wait(x->dev, x->ringFenceV, seg, x->ringSafeV, to);
        x->ringSafeV = to;
    }
    if (ei > x->ringSafeI)
    {
        u32 seg = RING_I_COUNT / RING_SEGS, to = (ei + seg - 1) / seg * seg;
        ring_wait(x->dev, x->ringFenceI, seg, x->ringSafeI, to);
        x->ringSafeI = to;
    }
    return 1;
}

static void batch_start(XbGx *x, u32 bytes, u32 indices)
{
    x->bV = x->vsV;
    x->bI = x->vsI;
    if (!g_gxVbRing) return;
    if (!x->ringV)
    {
        DWORD prot = PAGE_READWRITE | (g_gxVbRing == 2 ? PAGE_WRITECOMBINE : 0);
        x->ringV = (u8 *)XPhysicalAlloc(RING_V_BYTES, MAXULONG_PTR, 4096, prot);
        x->ringI = (u16 *)XPhysicalAlloc(RING_I_COUNT * 2, MAXULONG_PTR, 4096, prot);
        if (!x->ringV || !x->ringI)
        {
            CX_WARN("[xgx] vbring: no physical memory for the rings, off");
            if (x->ringV) XPhysicalFree(x->ringV);
            if (x->ringI) XPhysicalFree(x->ringI);
            x->ringV = NULL;
            x->ringI = NULL;
            g_gxVbRing = 0;
            return;
        }
        XGSetVertexBufferHeader(RING_V_BYTES, 0, D3DPOOL_DEFAULT, 0, &x->ringVb);
        XGOffsetResourceAddress(&x->ringVb, x->ringV);
        XGSetIndexBufferHeader(RING_I_COUNT * 2, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, 0, &x->ringIb);
        XGOffsetResourceAddress(&x->ringIb, x->ringI);
        x->ringHv = x->ringHi = 0;
        x->ringSafeV = x->ringSafeI = 0;
        memset(x->ringFenceV, 0, sizeof(x->ringFenceV));
        memset(x->ringFenceI, 0, sizeof(x->ringFenceI));
    }
    if (!ring_room(x, bytes > 65536 ? bytes : 65536, indices > 16384 ? indices : 16384))
    {
        DWORD f = x->dev->InsertFence();
        u32 s;
        if (x->ringHv + (bytes > 65536 ? bytes : 65536) > RING_V_BYTES || x->ringHv + bytes > RING_V_BYTES)
        {
            for (s = x->ringHv / (RING_V_BYTES / RING_SEGS); s < RING_SEGS; s++) x->ringFenceV[s] = f;
            x->ringHv = 0;
            x->ringSafeV = 0;
        }
        if (x->ringHi + (indices > 16384 ? indices : 16384) > RING_I_COUNT)
        {
            for (s = x->ringHi / (RING_I_COUNT / RING_SEGS); s < RING_SEGS; s++) x->ringFenceI[s] = f;
            x->ringHi = 0;
            x->ringSafeI = 0;
        }
        if (!ring_room(x, bytes, indices)) return;
    }
    x->bV = (float *)(x->ringV + x->ringHv);
    x->bI = x->ringI + x->ringHi;
}

static void ring_draw(XbGx *x)
{
    u32 vb = x->vsN * x->vsStride, nv = (x->ringHv + vb + 127) & ~127u, ni = (x->ringHi + x->vsNI + 63) & ~63u;
    u32 segV = RING_V_BYTES / RING_SEGS, segI = RING_I_COUNT / RING_SEGS;
    if (g_gxVbRing == 1)
    {
        u8 *p = x->ringV + (x->ringHv & ~127u), *e = x->ringV + x->ringHv + vb;
        for (; p < e; p += 128) __dcbst(0, p);
        p = (u8 *)(x->ringI + (x->ringHi & ~63u));
        e = (u8 *)(x->ringI + x->ringHi + x->vsNI);
        for (; p < e; p += 128) __dcbst(0, p);
        __sync();
    }
    if (!g_gxNoCall)
    {
        x->stats.callBytes += vb + x->vsNI * 2;
        if (x->fetchBatch) x->dev->SetStreamSource(0, &x->fetchVb[0], x->ringHv, 4);
        else x->dev->SetStreamSource(0, &x->ringVb, x->ringHv, x->vsStride);
        x->dev->SetIndices(&x->ringIb);
        x->dev->DrawIndexedVertices(D3DPT_TRIANGLELIST, 0, x->ringHi, x->vsNI);
    }
    if (nv > RING_V_BYTES) nv = RING_V_BYTES;
    if (ni > RING_I_COUNT) ni = RING_I_COUNT;
    if (nv / segV != x->ringHv / segV || ni / segI != x->ringHi / segI)
    {
        DWORD f = x->dev->InsertFence();
        u32 s;
        for (s = x->ringHv / segV; s < nv / segV && s < RING_SEGS; s++) x->ringFenceV[s] = f;
        for (s = x->ringHi / segI; s < ni / segI && s < RING_SEGS; s++) x->ringFenceI[s] = f;
    }
    x->ringHv = nv;
    x->ringHi = ni;
}

extern "C" DWORD __stdcall MmGetPhysicalAddress(void *address);

static int fetch_map_ram(XbGx *x)
{
    u32 pages = g_cxRamAlloc >> 16, k;
    const u8 *ram = x->sys->bus.ram;
    x->ramGpu = (u32 *)malloc(pages * 4);
    x->ramRunEnd = (u32 *)malloc(pages * 4);
    if (!x->ramGpu || !x->ramRunEnd) return 0;
    for (k = 0; k < pages; k++) x->ramGpu[k] = MmGetPhysicalAddress((void *)(ram + (k << 16)));
    x->ramRunEnd[pages - 1] = pages << 16;
    for (k = pages - 1; k-- > 0;)
        x->ramRunEnd[k] = x->ramGpu[k + 1] == x->ramGpu[k] + 65536 ? x->ramRunEnd[k + 1] : (k + 1) << 16;
    {
        u32 runs = 0;
        for (k = 0; k < pages; k = x->ramRunEnd[k] >> 16) runs++;
        CX_INFO("[xgx] gpufetch: emulated RAM at %p in %u physical runs (first page at GPU %08X)", ram, runs, x->ramGpu[0]);
    }
    if (!x->ramGpu[0])
    {
        CX_WARN("[xgx] gpufetch: no physical addresses (Xenia?): off");
        g_cxGxFetch = 0;
        return 0;
    }
    return 1;
}

static IDirect3DVertexDeclaration9 *fetch_decl(XbGx *x)
{
    D3DVERTEXELEMENT9 e[14];
    u32 k;
    if (x->fetchDecl) return x->fetchDecl;
    for (k = 0; k < 13; k++)
    {
        e[k].Stream = (WORD)k;
        e[k].Offset = 0;
        e[k].Type = D3DDECLTYPE_UBYTE4;
        e[k].Method = D3DDECLMETHOD_DEFAULT;
        e[k].Usage = (BYTE)(k ? D3DDECLUSAGE_TEXCOORD : D3DDECLUSAGE_POSITION);
        e[k].UsageIndex = (BYTE)(k ? k - 1 : 0);
    }
    e[13].Stream = 0xFF;
    e[13].Offset = 0;
    e[13].Type = D3DDECLTYPE_UNUSED;
    e[13].Method = 0;
    e[13].Usage = 0;
    e[13].UsageIndex = 0;
    x->dev->CreateVertexDeclaration(e, &x->fetchDecl);
    return x->fetchDecl;
}

static IDirect3DVertexShader9 *get_vs_fetch(XbGx *x, const CxGxVsKey *k, const CxGxFetch *f, u64 fkey)
{
    std::map<u64, ShaderRef>::iterator it = x->fshaders.find(fkey);
    ShaderRef *r;
    if (it != x->fshaders.end())
    {
        r = &it->second;
        if (r->state == 0) poll_shader(x, r, 1, NULL);
        return r->state == 1 ? (IDirect3DVertexShader9 *)r->sh : NULL;
    }
    r = &x->fshaders[fkey];
    r->sh = NULL;
    r->state = 0;
    x->stats.shaderCompiles++;
    if (!cx_gx_vs_fetch_source(k, f, x->src, sizeof(x->src)))
    {
        CX_ERROR("[xgx] fetch vertex shader %016llX: no source", (unsigned long long)fkey);
        r->state = -1;
        return NULL;
    }
    r->key = xb_ss_key(x->src, 1);
    return (IDirect3DVertexShader9 *)poll_shader(x, r, 1, x->src);
}

static void vs_put(XbGx *x, u32 start, const float *c, u32 n);

static void fetch_bind(XbGx *x)
{
    u32 k;
    if (!x->fetchBoundValid || memcmp(x->fetchBoundC, x->fetchC, sizeof(x->fetchC)))
    {
        vs_put(x, 204, x->fetchC[0], 7);
        memcpy(x->fetchBoundC, x->fetchC, sizeof(x->fetchC));
    }
    for (k = 1; k < 13; k++)
    {
        const IDirect3DVertexBuffer9 *want = (x->fetchArrays >> (k - 1)) & 1 ? &x->fetchVb[k] : &x->fetchVb[0];
        IDirect3DVertexBuffer9 *h;
        if (x->fetchBoundValid && x->fetchBoundBase[k] == want->Format.dword[0] && x->fetchBoundSize[k] == want->Format.dword[1])
            continue;
        x->fetchHdrSel[k] ^= 1;
        h = &x->fetchHdr[x->fetchHdrSel[k]][k];
        *h = *want;
        x->dev->SetStreamSource(k, h, 0, 4);
        x->fetchBoundBase[k] = want->Format.dword[0];
        x->fetchBoundSize[k] = want->Format.dword[1];
    }
    x->fetchBoundValid = 1;
}

static void flush_vs(XbGx *x)
{
    u64 t0;
    if (!x->vsN) return;
    t0 = now();
    if (g_gxNoCall >= 2)
    {
        x->stats.drawCalls++;
        x->fetchBatch = 0;
        x->palN = 0;
        x->vsN = x->vsNI = 0;
        return;
    }
    bind_efb(x);
    if (x->vsShader && x->vsDecl)
    {
        u64 ts = now(), td;
        int ok;
        set_vs(x, x->vsShader, x->vsDecl);
        ok = setup_pixels(x, &x->vsPipe);
        td = now();
        x->stats.tSetup += td - ts;
        if (ok)
        {
            if (x->fetchBatch) fetch_bind(x);
            if (x->mergeBatch && x->palN) vs_put(x, 212, x->pal[0], x->palN * 6);
            if (x->ringV && (u8 *)x->bV >= x->ringV && (u8 *)x->bV < x->ringV + RING_V_BYTES) ring_draw(x);
            else draw_indexed(x, x->vsN, x->vsNI, x->bI, x->bV, x->vsStride);
            x->stats.tCall += now() - td;
            slow_check(td, "draw batch", x->vsN, x->vsNI);
            x->stats.drawCalls++;
            x->stats.vertices += x->vsN;
            log_gpu_time(x, x->vsN, x->bV, x->vsStride);
            if (log_active(x) && g_gxLogBatch && s_frameBatch == (u32)g_gxLogBatch && x->bI)
            {
                u32 i, hi = 0, bad = 0;
                for (i = 0; i < x->vsNI; i++)
                {
                    u32 k = x->bI[i];
                    if (k > hi) hi = k;
                    if (k >= x->vsN) bad++;
                }
                CX_INFO("[gxlog]     %u indices, highest %u, %u past the %u vertices", x->vsNI, hi, bad, x->vsN);
                for (i = 0; i + 2 < x->vsNI && i < 600; i += 3)
                    CX_INFO("[gxlog]     t%u: %u %u %u", i / 3, x->bI[i], x->bI[i + 1], x->bI[i + 2]);
            }
        }
    }
    else
        x->skipped++;
    x->fetchBatch = 0;
    x->palN = 0;
    x->vsN = x->vsNI = 0;
    x->stats.tDraw += now() - t0;
    x->stats.tFlushed += now() - t0;
}

static void vs_put(XbGx *x, u32 start, const float *c, u32 n)
{
    if (g_gxNoCall >= 2) return;
    x->dev->SetVertexShaderConstantF(start, c, n);
}

static void vs_set(XbGx *x, u32 start, const float (*c)[4], u32 n, int all)
{
    u32 i = 0;
    if (!g_gxVsDiff || all)
    {
        vs_put(x, start, c[0], n);
        memcpy(x->vsShadow[start], c[0], n * 16);
        return;
    }
    while (i < n)
    {
        u32 e;
        if (cx_same_words(x->vsShadow[start + i], c[i], 16)) { i++; continue; }
        for (e = i + 1; e < n && !cx_same_words(x->vsShadow[start + e], c[e], 16); e++) {}
        vs_put(x, start + i, c[i], e - i);
        memcpy(x->vsShadow[start + i], c[i], (e - i) * 16);
        i = e;
    }
}

static void upload_consts(XbGx *x, const CxGxVsDraw *d)
{
    int all = 0;
    u64 mtx = d->dirtyMtx;
    if (log_active(x)) memcpy(x->logC, d->consts, sizeof(x->logC));
    u32 nrm = d->dirtyNrm, misc = d->dirtyMisc, i;
    if (g_gxNoConst && !x->vsConstLost) return;
    if (x->vsConstLost)
    {
        mtx = ~0ull;
        nrm = ~0u;
        misc = ~0u;
        x->vsConstLost = 0;
        all = 1;
    }
    if (mtx == ~0ull)
        vs_set(x, 0, d->consts, 64, all);
    else
        for (i = 0; i < 64; i++)
            if ((mtx >> i) & 1)
            {
                u32 e = i;
                while (e + 1 < 64 && ((mtx >> (e + 1)) & 1)) e++;
                vs_set(x, i, d->consts + i, e - i + 1, all);
                i = e;
            }
    if (nrm == ~0u) vs_set(x, 64, d->consts + 64, 32, all);
    else
        for (i = 0; i < 32; i++)
            if ((nrm >> i) & 1) vs_set(x, 64 + i, d->consts + 64 + i, 1, all);
    for (i = 0; i < 8; i++)
        if ((misc >> i) & 1) vs_set(x, 96 + 5 * i, d->consts + 96 + 5 * i, 5, all);
    if ((misc >> 8) & 1) vs_set(x, 136, d->consts + 136, 172 - 136, all);
    if ((misc >> 9) & 1) vs_set(x, CX_VS_DECODE, d->consts + CX_VS_DECODE, CX_VS_CONSTS - CX_VS_DECODE, all);
}

static CX_NOINLINE int same_pipe_slow(CxGxPipe *batch, const CxGxPipe *p)
{
    u32 serial = batch->serial;
    int same;
    batch->serial = p->serial;
    same = cx_same_words(batch, p, sizeof(*p));
    if (!same) batch->serial = serial;
    return same;
}

static int same_pipe(CxGxPipe *batch, const CxGxPipe *p)
{
    if (batch->serial == p->serial) return 1;
    return same_pipe_slow(batch, p);
}

static int merge_ok(XbGx *x, const CxGxVsDraw *d)
{
    const float (*c)[4] = d->consts;
    int pn = (int)c[168][0], q, g;
    u32 rows;
    if (pn < 0 || pn > 61 || d->dirtyMisc || x->vsConstLost) { x->stats.mergeFail[2]++; return 0; }
    q = pn & 31;
    rows = 7u;
    if (d->dirtyMtx & ~((u64)rows << pn)) { x->stats.mergeFail[0]++; return 0; }
    if (d->dirtyNrm & ~(rows << q)) { x->stats.mergeFail[1]++; return 0; }
    for (g = 0; g < (int)d->key->numTexGen; g++)
    {
        int tm = (int)c[168 + (g + 1) / 4][(g + 1) & 3];
        if (tm != pn && tm + 2 >= pn && tm <= pn + 2) { x->stats.mergeFail[3]++; return 0; }
    }
    if (x->palN >= 7 && (x->palPn != pn || d->dirtyMtx || d->dirtyNrm)) { x->stats.mergeFail[4]++; return 0; }
    x->stats.merged++;
    return 1;
}

static u32 merge_slot(XbGx *x, const CxGxVsDraw *d)
{
    const float (*c)[4] = d->consts;
    int pn = (int)c[168][0], q = pn & 31, k;
    if (x->palN && x->palPn == pn && !d->dirtyMtx && !d->dirtyNrm) return x->palN - 1;
    if (x->palN >= 7) x->palN = 6;
    for (k = 0; k < 3; k++)
    {
        memcpy(x->pal[x->palN * 6 + k], c[pn + k], 16);
        memcpy(x->pal[x->palN * 6 + 3 + k], c[64 + q + k], 16);
    }
    x->palPn = pn;
    return x->palN++;
}

static int batch_break(XbGx *x, const CxGxPipe *p, const CxGxVsDraw *d, int merged = 0)
{
    if (!g_gxNoBreak && !merged)
    {
        if (d->dirtyMtx) return 0;
        if (d->dirtyNrm) return 1;
        if (d->dirtyMisc & 0xFF) return 2;
        if (d->dirtyMisc & 0x100) return 3;
    }
    if (d->dirtyMisc & 0x200) return 4;
    if (x->vsConstLost) return 2;
    if (x->vsKey != d->key->hash)
    {
        if (g_gxKeyDiff)
        {
            const CxGxVsKey *a = &x->vsKeyCopy, *b = d->key;
            u32 *k = x->stats.keyDiff;
            if (a->inputs != b->inputs)
            {
                u32 bit, xo = a->inputs ^ b->inputs;
                k[0]++;
                for (bit = 0; bit < 16; bit++)
                    if ((xo >> bit) & 1) x->stats.keyBits[bit]++;
            }
            if (a->numTexGen != b->numTexGen) k[1]++;
            if (a->numChan != b->numChan) k[2]++;
            if (memcmp(a->color, b->color, sizeof(a->color))) k[3]++;
            if (memcmp(a->alpha, b->alpha, sizeof(a->alpha))) k[4]++;
            if (memcmp(a->texInfo, b->texInfo, sizeof(a->texInfo))) k[5]++;
            if (a->postNormalize != b->postNormalize) k[6]++;
            if (a->dualTex != b->dualTex) k[7]++;
            if (a->projOrtho != b->projOrtho) k[8]++;
            if (a->pnIdx != b->pnIdx) k[9]++;
            if (x->vsKeyPrev == b->hash) k[10]++;
        }
        return 5;
    }
    if (x->vsN + d->count > VS_BATCH_VERTICES || x->vsNI + d->indexCount > VS_BATCH_INDICES) return 7;
    if ((u8 *)x->bV != (u8 *)x->vsV && !ring_room(x, (x->vsN + d->count) * x->vsStride, x->vsNI + d->indexCount)) return 7;
    if (g_gxOnePs)
    {
        const CxGxPipe *a = &x->vsPipe;
        if (a->cull != p->cull || a->zMode != p->zMode || a->blendMode != p->blendMode || a->pixelFmt != p->pixelFmt ||
            memcmp(a->scissor, p->scissor, sizeof(a->scissor)) ||
            (g_gxOnePs < 2 && (a->texUsed != p->texUsed || memcmp(a->tex, p->tex, sizeof(a->tex)))))
            return 6;
        return -1;
    }
    if (!same_pipe(&x->vsPipe, p))
    {
        if (g_gxKeyDiff)
        {
            const CxGxPipe *a = &x->vsPipe;
            u32 *k = x->stats.pipeDiff;
            if (a->psHash != p->psHash) k[0]++;
            if (memcmp(a->tevReg, p->tevReg, sizeof(a->tevReg))) k[1]++;
            if (memcmp(a->konst, p->konst, sizeof(a->konst))) k[2]++;
            if (memcmp(a->alphaRef, p->alphaRef, sizeof(a->alphaRef))) k[3]++;
            if (memcmp(a->fog, p->fog, sizeof(a->fog)) || memcmp(a->fogColor, p->fogColor, sizeof(a->fogColor))) k[4]++;
            if (memcmp(a->indMtx, p->indMtx, sizeof(a->indMtx))) k[5]++;
            if (a->texUsed != p->texUsed || memcmp(a->tex, p->tex, sizeof(a->tex))) k[6]++;
            if (memcmp(a->su, p->su, sizeof(a->su))) k[7]++;
            if (a->cull != p->cull) k[8]++;
            if (a->zMode != p->zMode) k[9]++;
            if (a->blendMode != p->blendMode) k[10]++;
            if (a->pixelFmt != p->pixelFmt || memcmp(a->scissor, p->scissor, sizeof(a->scissor))) k[11]++;
        }
        return 6;
    }
    return -1;
}

static void xg_draw_vs(void *user, const CxGxPipe *p, const CxGxVsDraw *d)
{
    XbGx *x = (XbGx *)user;
    u32 stride = cx_gx_vs_stride(d->key->inputs), i, base;
    int dirty = d->dirtyMtx || d->dirtyNrm || d->dirtyMisc || x->vsConstLost;
    u64 t0 = dnow();
    x->stats.draws++;
    flush(x);
    if (x->vsN && x->fetchBatch)
    {
        x->stats.breaks[5]++;
        flush_vs(x);
    }
    if (x->vsN)
    {
        int merged = (d->key->inputs & CX_VS_MERGE) && x->mergeBatch && x->vsKey == d->key->hash && merge_ok(x, d);
        int why = batch_break(x, p, d, merged);
        if (why >= 0)
        {
            x->stats.breaks[why]++;
            flush_vs(x);
        }
    }
    if (dirty)
    {
        u64 tc = dnow();
        upload_consts(x, d);
        x->stats.tConsts += dnow() - tc;
    }
    if (d->count > VS_BATCH_VERTICES || d->indexCount > VS_BATCH_INDICES)
    {
        if (g_gxNoCall >= 2) return;
        IDirect3DVertexShader9 *vs = get_vs(x, d->key);
        IDirect3DVertexDeclaration9 *decl = get_decl(x, d->key->inputs);
        bind_efb(x);
        if (vs && decl && (d->key->inputs & CX_VS_MERGE))
        {
            x->palN = 0;
            merge_slot(x, d);
            vs_put(x, 212, x->pal[0], 6);
            x->palN = 0;
        }
        if (vs && decl)
        {
            set_vs(x, vs, decl);
            if (setup_pixels(x, p))
            {
                draw_indexed(x, d->count, d->indexCount, d->indices, d->vertices, stride);
                x->stats.drawCalls++;
                x->stats.vertices += d->count;
                log_gpu_time(x, d->count);
            }
        }
        else
            x->skipped++;
        x->stats.tDraw += dnow() - t0;
        return;
    }
    if (!x->vsN)
    {
        if (x->vsPipe.serial != p->serial) memcpy(&x->vsPipe, p, sizeof(*p));
        if (g_gxKeyDiff)
        {
            x->vsKeyPrev = x->vsKey;
            x->vsKeyCopy = *d->key;
        }
        x->vsKey = d->key->hash;
        if (log_active(x)) log_vs(x, d);
        x->vsStride = stride;
        batch_start(x, d->count * stride, d->indexCount);
        x->mergeBatch = (d->key->inputs & CX_VS_MERGE) != 0;
        x->palN = 0;
        x->vsShader = get_vs(x, d->key);
        x->vsDecl = get_decl(x, d->key->inputs);
    }
    base = x->vsN;
    {
        u64 ta = dnow();
        memcpy((u8 *)x->bV + base * stride, d->vertices, d->count * stride);
        if (d->key->inputs & CX_VS_MERGE)
        {
            float sl = (float)merge_slot(x, d);
            float *v = (float *)((u8 *)x->bV + base * stride);
            for (i = 0; i < d->count; i++) v[i * (stride / 4) + 3] = sl;
        }
        for (i = 0; i < d->indexCount; i++) x->bI[x->vsNI + i] = (u16)(d->indices[i] + base);
        x->stats.tAppend += dnow() - ta;
    }
    x->vsN += d->count;
    x->vsNI += d->indexCount;
    x->stats.tDraw += dnow() - t0;
    slow_check(t0, "draw (GPU transform)", d->count, d->indexCount);
}

static float *xg_vs_begin(void *user, const CxGxPipe *p, const CxGxVsDraw *d, u16 **idx, u32 *base)
{
    XbGx *x = (XbGx *)user;
    u32 stride;
    int dirty;
    u64 t0;
    if (d->count > VS_BATCH_VERTICES || d->indexCount > VS_BATCH_INDICES) return NULL;
    t0 = dnow();
    stride = cx_gx_vs_stride(d->key->inputs);
    dirty = d->dirtyMtx || d->dirtyNrm || d->dirtyMisc || x->vsConstLost;
    x->stats.draws++;
    flush(x);
    if (x->vsN && x->fetchBatch)
    {
        x->stats.breaks[5]++;
        flush_vs(x);
    }
    if (x->vsN)
    {
        int merged = (d->key->inputs & CX_VS_MERGE) && x->mergeBatch && x->vsKey == d->key->hash && merge_ok(x, d);
        int why = batch_break(x, p, d, merged);
        if (why >= 0)
        {
            x->stats.breaks[why]++;
            flush_vs(x);
        }
    }
    if (dirty)
    {
        u64 tc = dnow();
        upload_consts(x, d);
        x->stats.tConsts += dnow() - tc;
    }
    if (!x->vsN)
    {
        if (x->vsPipe.serial != p->serial) memcpy(&x->vsPipe, p, sizeof(*p));
        if (g_gxKeyDiff)
        {
            x->vsKeyPrev = x->vsKey;
            x->vsKeyCopy = *d->key;
        }
        x->vsKey = d->key->hash;
        if (log_active(x)) log_vs(x, d);
        x->vsStride = stride;
        batch_start(x, d->count * stride, d->indexCount);
        x->mergeBatch = (d->key->inputs & CX_VS_MERGE) != 0;
        x->palN = 0;
        x->vsShader = get_vs(x, d->key);
        x->vsDecl = get_decl(x, d->key->inputs);
    }
    if (d->key->inputs & CX_VS_MERGE) ((CxGxVsDraw *)d)->slot = merge_slot(x, d);
    *idx = x->bI + x->vsNI;
    *base = x->vsN;
    x->stats.tDraw += dnow() - t0;
    return (float *)((u8 *)x->bV + x->vsN * stride);
}

static u8 *xg_vs_fetch_begin(void *user, const CxGxPipe *p, const CxGxVsDraw *d, const CxGxFetch *f, u16 **idx, u32 *base)
{
    XbGx *x = (XbGx *)user;
    u32 k, gpu[12];
    u64 fkey;
    int dirty, same;
    if (!g_gxVbRing || d->count > VS_BATCH_VERTICES || d->indexCount > VS_BATCH_INDICES) return NULL;
    if (!x->ramGpu && !fetch_map_ram(x)) return NULL;
    for (k = 0; k < 12; k++)
        if ((f->arrays >> k) & 1)
        {
            u32 b = f->arrBase[k] & g_cxRamMask, len = f->arrBytes[k] + 4;
            if (b + len > g_cxRamAlloc || b + len > x->ramRunEnd[b >> 16]) return NULL;
            gpu[k] = x->ramGpu[b >> 16] + (b & 0xFFFF);
        }
    fkey = d->key->hash * 1000003ull ^ f->hash;
    dirty = d->dirtyMtx || d->dirtyNrm || d->dirtyMisc || x->vsConstLost;
    x->stats.draws++;
    flush(x);
    if (x->vsN)
    {
        int why = -1;
        same = x->fetchBatch && x->fetchKey == fkey && x->vsStride == f->vtxBytes && x->fetchArrays == f->arrays;
        for (k = 0; same && k < 12; k++)
            if (((f->arrays >> k) & 1) && (x->fetchBase[k] != f->arrBase[k] || x->fetchStride[k] != f->arrStride[k])) same = 0;
        if (!same) why = 5;
        else why = batch_break(x, p, d);
        if (why >= 0)
        {
            x->stats.breaks[why]++;
            flush_vs(x);
        }
    }
    if (dirty)
    {
        u64 tc = dnow();
        upload_consts(x, d);
        x->stats.tConsts += dnow() - tc;
    }
    if (!x->vsN)
    {
        if (x->vsPipe.serial != p->serial) memcpy(&x->vsPipe, p, sizeof(*p));
        x->vsKey = d->key->hash;
        x->vsStride = f->vtxBytes;
        batch_start(x, d->count * f->vtxBytes, d->indexCount);
        if (!x->ringV || (u8 *)x->bV < x->ringV || (u8 *)x->bV >= x->ringV + RING_V_BYTES) return NULL;
        x->fetchVb[0] = x->ringVb;
        x->fetchVb[0].Format.Endian = GPUENDIAN_NONE;
        x->vsShader = get_vs_fetch(x, d->key, f, fkey);
        x->vsDecl = fetch_decl(x);
        x->fetchBatch = 1;
        x->fetchKey = fkey;
        x->fetchArrays = f->arrays;
        memset(x->fetchC, 0, sizeof(x->fetchC));
        for (k = 0; k < 12; k++)
            if ((f->arrays >> k) & 1)
            {
                u32 b = f->arrBase[k] & g_cxRamMask, s = 1 + k;
                IDirect3DVertexBuffer9 *vb = &x->fetchVb[s];
                x->fetchBase[k] = f->arrBase[k];
                x->fetchStride[k] = f->arrStride[k];
                XGSetVertexBufferHeader(x->ramRunEnd[b >> 16] - b + 4, 0, D3DPOOL_DEFAULT, 0, vb);
                vb->Format.BaseAddress = gpu[k] >> 2;
                vb->Format.Size = (x->ramRunEnd[b >> 16] - b + 4) >> 2;
                vb->Format.Endian = GPUENDIAN_NONE;
                x->fetchC[s >> 1][(s & 1) * 2] = (float)(gpu[k] & 3);
                x->fetchC[s >> 1][(s & 1) * 2 + 1] = (float)f->arrStride[k];
            }
    }
    *idx = x->bI + x->vsNI;
    *base = x->vsN;
    return (u8 *)x->bV + x->vsN * x->vsStride;
}

static int xg_dl_store(void *user, const float *v, u32 nv, u32 stride, const u16 *idx, u32 ni, u32 handle[4])
{
    XbGx *x = (XbGx *)user;
    u32 vb = nv * stride * 4, nvAt, niAt;
    u8 *p, *e;
    if (!x->dlcV)
    {
        x->dlcV = (u8 *)XPhysicalAlloc(DLC_V_BYTES, MAXULONG_PTR, 4096, PAGE_READWRITE);
        x->dlcI = (u16 *)XPhysicalAlloc(DLC_I_COUNT * 2, MAXULONG_PTR, 4096, PAGE_READWRITE);
        if (!x->dlcV || !x->dlcI)
        {
            CX_WARN("[xgx] display list cache: no physical memory");
            if (x->dlcV) XPhysicalFree(x->dlcV);
            if (x->dlcI) XPhysicalFree(x->dlcI);
            x->dlcV = NULL;
            x->dlcI = NULL;
            return 0;
        }
        XGSetVertexBufferHeader(DLC_V_BYTES, 0, D3DPOOL_DEFAULT, 0, &x->dlcVb);
        XGOffsetResourceAddress(&x->dlcVb, x->dlcV);
        XGSetIndexBufferHeader(DLC_I_COUNT * 2, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, 0, &x->dlcIb);
        XGOffsetResourceAddress(&x->dlcIb, x->dlcI);
        x->dlcHv = x->dlcHi = 0;
    }
    if (vb > DLC_V_BYTES / 3 || ni > DLC_I_COUNT / 4) { x->stats.dlcTooBig++; return 0; }
    if (x->dlcHv + vb > DLC_V_BYTES || x->dlcHi + ni > DLC_I_COUNT)
    {
        if (x->dlcHv + vb > DLC_V_BYTES) x->stats.dlcFullV++;
        else x->stats.dlcFullI++;
        if (x->dlcGen && x->frame - x->dlcFullAt < 180)
        {
            x->dlcPauseUntil = x->frame + 900;
            x->stats.dlcPauses++;
        }
        x->dlcFullAt = x->frame;
        flush(x);
        flush_vs(x);
        x->dev->BlockUntilIdle();
        x->dlcHv = x->dlcHi = 0;
        x->dlcGen++;
    }
    nvAt = x->dlcHv;
    niAt = x->dlcHi;
    x->stats.dlcStores++;
    x->stats.dlcStoreKB += (vb + 1023) >> 10;
    x->stats.dlcStoreIdx += ni;
    x->stats.dlcStrides += stride * 4;
    memcpy(x->dlcV + nvAt, v, vb);
    memcpy(x->dlcI + niAt, idx, ni * 2);
    for (p = x->dlcV + (nvAt & ~127u), e = x->dlcV + nvAt + vb; p < e; p += 128) __dcbst(0, p);
    for (p = (u8 *)(x->dlcI + (niAt & ~63u)), e = (u8 *)(x->dlcI + niAt + ni); p < e; p += 128) __dcbst(0, p);
    __sync();
    x->dlcHv = (nvAt + vb + 127) & ~127u;
    x->dlcHi = (niAt + ni + 63) & ~63u;
    handle[0] = nvAt;
    handle[1] = niAt;
    handle[2] = handle[3] = 0;
    return 1;
}

static u32 xg_dl_gen(void *user) { return ((XbGx *)user)->dlcGen; }
static int xg_dl_paused(void *user) { XbGx *x = (XbGx *)user; return (s32)(x->dlcPauseUntil - x->frame) > 0; }

static void xg_dl_draw(void *user, const CxGxPipe *p, const CxGxVsDraw *d, const CxGxDlCached *c)
{
    XbGx *x = (XbGx *)user;
    IDirect3DVertexShader9 *vs;
    IDirect3DVertexDeclaration9 *decl;
    u64 t0 = dnow();
    x->stats.draws++;
    flush(x);
    flush_vs(x);
    if (d->dirtyMtx || d->dirtyNrm || d->dirtyMisc || x->vsConstLost)
    {
        u64 tc = dnow();
        upload_consts(x, d);
        x->stats.tConsts += dnow() - tc;
    }
    if (g_gxNoCall >= 2) return;
    vs = get_vs(x, d->key);
    decl = get_decl(x, d->key->inputs);
    bind_efb(x);
    if (vs && decl)
    {
        set_vs(x, vs, decl);
        if (setup_pixels(x, p) && !g_gxNoCall)
        {
            u32 k;
            x->dev->SetStreamSource(0, &x->dlcVb, c->handle[0], c->stride * 4);
            x->dev->SetIndices(&x->dlcIb);
            for (k = 0; k < c->nChunks; k++)
            {
                u32 end = k + 1 < c->nChunks ? c->chunkI[k + 1] : c->ni;
                x->dev->DrawIndexedVertices(D3DPT_TRIANGLELIST, c->chunkV[k], c->handle[1] + c->chunkI[k], end - c->chunkI[k]);
                x->stats.drawCalls++;
            }
            x->stats.vertices += c->nv;
        }
    }
    else
        x->skipped++;
    x->stats.tDraw += dnow() - t0;
}

static void xg_vs_end(void *user, u32 count, u32 indexCount)
{
    XbGx *x = (XbGx *)user;
    x->vsN += count;
    x->vsNI += indexCount;
}

static void xg_draw(void *user, const CxGxPipe *p, const CxGxVertex *v, u32 count)
{
    XbGx *x = (XbGx *)user;
    u64 t0 = now();
    x->stats.draws++;
    if (x->vsN) x->stats.breaks[9]++;
    flush_vs(x);
    if (x->batchN && (x->batchN + count > BATCH_VERTICES || (x->batchPipe.serial != p->serial && !cx_same_words(&x->batchPipe, p, sizeof(*p)))))
        flush(x);
    if (count > BATCH_VERTICES)
    {
        draw_now(x, p, v, count);
        return;
    }
    if (!x->batchN) memcpy(&x->batchPipe, p, sizeof(*p));
    memcpy(x->batch + x->batchN, v, count * sizeof(*v));
    x->batchN += count;
    x->stats.tDraw += now() - t0;
}

static void resolve_efb(XbGx *x, IDirect3DTexture9 *tex)
{
    x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, NULL, tex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
}

static IDirect3DPixelShader9 *copy_shader(XbGx *x, const CxGxCopy *c)
{
    u32 dz = c->depth ? (x->copySrcZA ? 2u : 1u) : 0u;
    u32 key = c->format | (c->intensity << 8) | ((dz & 1) << 9) | ((c->filter ? 1u : 0u) << 10) | ((c->half ? 1u : 0u) << 11) | ((dz >> 1) << 12);
    std::map<u32, IDirect3DPixelShader9 *>::iterator it = x->copyShaders.find(key);
    IDirect3DPixelShader9 *ps = NULL;
    if (it != x->copyShaders.end()) return it->second;
    if (cx_gx_copy_ps_source(c->format, (int)c->intensity, (int)dz, (int)(c->filter != 0), (int)(c->half != 0), x->src, sizeof(x->src))) ps = compile_ps(x->dev, x->src);
    x->copyShaders[key] = ps;
    return ps;
}

static TexEntry *copy_parent(XbGx *x, const CxGxCopy *c, D3DPOINT *at)
{
    u32 tw = c->half ? c->w / 2 : c->w, th = c->half ? c->h / 2 : c->h;
    u32 bw = c->format <= 2 ? 8 : 4, bh = c->format == 0 ? 8 : 4, bb = c->format == 6 ? 64 : 32;
    std::map<u64, TexEntry>::iterator it;
    if (!g_gxCopyPart || c->format > 6 || !tw || !th || (tw & 31) || (th & 31)) return NULL;
    if (c->stride <= tw / bw * bb) return NULL;
    for (it = x->textures.begin(); it != x->textures.end(); ++it)
    {
        TexEntry *e = &it->second;
        const CxGxTex *t = &e->src;
        u32 row, off, px, py;
        if (!e->tex || t->format != c->format || t->tmem || c->dest <= t->addr || x->frame - e->used > 2) continue;
        if ((t->width & 31) || (t->height & 31)) continue;
        row = t->width / bw * bb;
        off = c->dest - t->addr;
        if (row != c->stride || off >= row * (t->height / bh) || off % bb) continue;
        px = off % row / bb * bw;
        py = off / row * bh;
        if ((px & 31) || (py & 31) || px + tw > t->width || py + th > t->height || cx_gx_tex_levels(t) != 1) continue;
        if (e->checked != x->frame) tex_refresh(x, e, t);
        if (!e->tiled)
        {
            IDirect3DTexture9 *n = upload(x, t, 1);
            if (!n) return NULL;
            retire(x, e->tex);
            e->tex = n;
            e->tiled = 1;
            CX_INFO("[xgx] texture %08X %ux%u f%u takes EFB copies into its parts (%ux%u at %u,%u)", t->addr, t->width, t->height, t->format,
                    tw, th, px, py);
        }
        at->x = (LONG)px;
        at->y = (LONG)py;
        return e;
    }
    return NULL;
}

static void convert_copy(XbGx *x, CopySlot *s, const CxGxCopy *c)
{
    D3DPOINT at;
    TexEntry *parent = copy_parent(x, c, &at);
    u32 tw = c->half ? c->w / 2 : c->w, th = c->half ? c->h / 2 : c->h, aw, ah;
    IDirect3DPixelShader9 *ps = copy_shader(x, c);
    D3DVIEWPORT9 vp;
    D3DRECT r;
    PresentVtx q[4];
    float u0 = (float)c->x / CX_EFB_W, v0 = (float)c->y / CX_EFB_H;
    float u1 = (float)(c->x + c->w) / CX_EFB_W, v1 = (float)(c->y + c->h) / CX_EFB_H;
    if (!tw) tw = 1;
    if (!th) th = 1;
    aw = (tw + 31) & ~31u;
    ah = (th + 7) & ~7u;
    if (s->tex && (s->texW != aw || s->texH != ah))
    {
        retire(x, s->tex);
        s->tex = NULL;
    }
    if (!s->tex && FAILED(x->dev->CreateTexture(aw, ah, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s->tex, NULL))) s->tex = NULL;
    if (!s->tex || !ps || !x->copySrc) return;
    s->texW = aw;
    s->texH = ah;
    if (c->depth) x->stats.efbCopyDepth++;
    if (c->depth && x->copySrcZA) x->dev->Resolve(D3DRESOLVE_DEPTHSTENCIL, NULL, x->copySrcZ, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    else x->dev->Resolve(c->depth ? D3DRESOLVE_RENDERTARGET1 : D3DRESOLVE_RENDERTARGET0, NULL, x->copySrc, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    x->dev->SetRenderTarget(0, x->convert);
    x->dev->SetRenderTarget(1, NULL);
    x->dev->SetDepthStencilSurface(NULL);
    x->efbBound = 0;
    vp.X = vp.Y = 0;
    vp.Width = tw;
    vp.Height = th;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    x->dev->SetViewport(&vp);
    x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    set_vs(x, x->vsQuad, x->declPresent);
    x->dev->SetPixelShader(ps);
    if (c->filter)
    {
        float f[8];
        f[0] = (float)c->filtP;
        f[1] = (float)c->filtC;
        f[2] = (float)c->filtN;
        f[3] = c->gamma == 0 ? 0.0f : c->gamma == 1 ? 1.0f / 1.7f : 1.0f / 2.2f;
        f[4] = ((c->clampTB & 1) ? (float)c->y + 0.5f : 0.5f) / CX_EFB_H;
        f[5] = ((c->clampTB & 2) ? (float)(c->y + c->h) - 0.5f : (float)CX_EFB_H - 0.5f) / CX_EFB_H;
        f[6] = 1.0f / CX_EFB_H;
        f[7] = 0.0f;
        x->dev->SetPixelShaderConstantF(0, f, 2);
        x->psShadowOk = 0;
    }
    x->dev->SetTexture(0, c->depth && x->copySrcZA ? (IDirect3DTexture9 *)x->copySrcZA : x->copySrc);
    x->dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    x->dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    x->dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    x->dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    x->dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    q[0].x = -1.0f, q[0].y = 1.0f, q[0].u = u0, q[0].v = v0;
    q[1].x = 1.0f, q[1].y = 1.0f, q[1].u = u1, q[1].v = v0;
    q[2].x = -1.0f, q[2].y = -1.0f, q[2].u = u0, q[2].v = v1;
    q[3].x = 1.0f, q[3].y = -1.0f, q[3].u = u1, q[3].v = v1;
    x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(PresentVtx));
    x->dev->SetTexture(0, x->dummy);
    r.x1 = r.y1 = 0;
    r.x2 = (LONG)aw;
    r.y2 = (LONG)ah;
    x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s->tex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    if (parent)
    {
        x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, parent->tex, &at, 0, 0, NULL, 0.0f, 0, NULL);
        x->stats.efbCopyParts++;
    }
    x->curPs = NULL;
    bind_efb(x);
}

int g_gxXfbFilter = 1;
static int filter_xfb(XbGx *x, IDirect3DTexture9 *tex, const CxGxCopy *c)
{
    CxGxCopy k = *c;
    IDirect3DPixelShader9 *ps;
    D3DVIEWPORT9 vp;
    PresentVtx q[4];
    float f[8];
    if (!g_gxXfbFilter || !x->copySrc) return 0;
    if (g_gxXfbFilter == 1)
    {
        k.filtC += k.filtP + k.filtN;
        k.filtP = k.filtN = 0;
    }
    if (!k.filtP && !k.filtN && k.filtC == 64 && !k.gamma) return 0;
    k.format = 6;
    k.intensity = 0;
    k.depth = 0;
    k.half = 0;
    k.filter = 1;
    ps = copy_shader(x, &k);
    if (!ps) return 0;
    x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, NULL, x->copySrc, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    x->dev->SetRenderTarget(0, x->convert);
    x->dev->SetRenderTarget(1, NULL);
    x->dev->SetDepthStencilSurface(NULL);
    x->efbBound = 0;
    vp.X = vp.Y = 0;
    vp.Width = CX_EFB_W;
    vp.Height = CX_EFB_H;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    x->dev->SetViewport(&vp);
    x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    set_vs(x, x->vsQuad, x->declPresent);
    x->dev->SetPixelShader(ps);
    f[0] = (float)k.filtP;
    f[1] = (float)k.filtC;
    f[2] = (float)k.filtN;
    f[3] = k.gamma == 0 ? 0.0f : k.gamma == 1 ? 1.0f / 1.7f : 1.0f / 2.2f;
    f[4] = ((k.clampTB & 1) ? (float)k.y + 0.5f : 0.5f) / CX_EFB_H;
    f[5] = ((k.clampTB & 2) ? (float)(k.y + k.h) - 0.5f : (float)CX_EFB_H - 0.5f) / CX_EFB_H;
    f[6] = 1.0f / CX_EFB_H;
    f[7] = 0.0f;
    x->dev->SetPixelShaderConstantF(0, f, 2);
    x->psShadowOk = 0;
    x->dev->SetTexture(0, x->copySrc);
    x->dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    x->dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    x->dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    x->dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    x->dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    q[0].x = -1.0f, q[0].y = 1.0f, q[0].u = 0.0f, q[0].v = 0.0f;
    q[1].x = 1.0f, q[1].y = 1.0f, q[1].u = 1.0f, q[1].v = 0.0f;
    q[2].x = -1.0f, q[2].y = -1.0f, q[2].u = 0.0f, q[2].v = 1.0f;
    q[3].x = 1.0f, q[3].y = -1.0f, q[3].u = 1.0f, q[3].v = 1.0f;
    x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(PresentVtx));
    x->dev->SetTexture(0, x->dummy);
    x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, NULL, tex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    x->curPs = NULL;
    bind_efb(x);
    x->stats.xfbFiltered++;
    return 1;
}

static void encode_copy(u8 *dst, const u32 *src, u32 pitch, u32 w, u32 h, u32 format)
{
    u32 bw, bh, bytes, x, y, row;
    switch (format)
    {
    case 0: bw = 8; bh = 8; bytes = 32; break;
    case 1: case 2: case 7: case 8: case 9: case 10: bw = 8; bh = 4; bytes = 32; break;
    case 6: bw = 4; bh = 4; bytes = 64; break;
    default: bw = 4; bh = 4; bytes = 32; break;
    }
    row = ((w + bw - 1) / bw) * bytes;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            u32 v = src[y * pitch + x], a = v >> 24, r = (v >> 16) & 0xFF, g = (v >> 8) & 0xFF, b = v & 0xFF;
            u8 *blk = dst + (y / bh) * row + (x / bw) * bytes;
            u32 idx = (y % bh) * bw + (x % bw), t;
            switch (format)
            {
            case 0:
                if (idx & 1) blk[idx >> 1] = (u8)((blk[idx >> 1] & 0xF0) | (r >> 4));
                else blk[idx >> 1] = (u8)((blk[idx >> 1] & 0x0F) | (r & 0xF0));
                break;
            case 1: case 7: case 8: case 9: case 10: blk[idx] = (u8)r; break;
            case 2: blk[idx] = (u8)((a & 0xF0) | (r >> 4)); break;
            case 3: case 11: case 12: blk[2 * idx] = (u8)a; blk[2 * idx + 1] = (u8)r; break;
            case 4:
                t = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
                blk[2 * idx] = (u8)(t >> 8);
                blk[2 * idx + 1] = (u8)t;
                break;
            case 5:
                if (a >= 0xE0) t = 0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
                else t = ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
                blk[2 * idx] = (u8)(t >> 8);
                blk[2 * idx + 1] = (u8)t;
                break;
            case 6:
                blk[2 * idx] = (u8)a;
                blk[2 * idx + 1] = (u8)r;
                blk[32 + 2 * idx] = (u8)g;
                blk[32 + 2 * idx + 1] = (u8)b;
                break;
            default:
                break;
            }
        }
}

u32 g_gxCopyLive;

static void encode_copy(u8 *dst, const u32 *src, u32 pitch, u32 w, u32 h, u32 format);
static IDirect3DPixelShader9 *copy_shader(XbGx *x, const CxGxCopy *c);

static u32 copy_bytes(u32 tw, u32 th, u32 format)
{
    u32 bw, bh, bytes;
    switch (format)
    {
    case 0: bw = 8; bh = 8; bytes = 32; break;
    case 1: case 2: case 7: case 8: case 9: case 10: bw = 8; bh = 4; bytes = 32; break;
    case 6: bw = 4; bh = 4; bytes = 64; break;
    default: bw = 4; bh = 4; bytes = 32; break;
    }
    return ((tw + bw - 1) / bw) * ((th + bh - 1) / bh) * bytes;
}

static void live_readback(XbGx *x)
{
    u32 prev = x->rbCur ^ 1, i, n;
    if (x->rbN[prev] && x->rbTex[prev])
    {
        D3DLOCKED_RECT lr;
        x->dev->BlockOnFence(x->rbFence[prev]);
        if (SUCCEEDED(x->rbTex[prev]->LockRect(0, &lr, NULL, D3DLOCK_READONLY)))
        {
            u32 k, hmax = 0;
            for (i = 0; i < x->rbN[prev]; i++)
                if (x->rbE[prev][i].py + x->rbE[prev][i].h > hmax) hmax = x->rbE[prev][i].py + x->rbE[prev][i].h;
            hmax = (hmax + 31) & ~31u;
            for (k = 0; k < hmax * RB_W * 4 && k < RB_W * RB_H * 4; k += 128) __dcbf(k, lr.pBits);
            for (i = 0; i < x->rbN[prev]; i++)
            {
                const XbGx::RbEntry *e = &x->rbE[prev][i];
                u32 w32 = (e->w + 31) & ~31u, h32 = (e->h + 31) & ~31u, len = copy_bytes(e->w, e->h, e->format);
                RECT r;
                POINT p;
                u8 *dst;
                r.left = (LONG)e->px;
                r.top = (LONG)e->py;
                r.right = (LONG)(e->px + w32);
                r.bottom = (LONG)(e->py + h32);
                p.x = p.y = 0;
                XGUntileSurface(x->rbUntiled, w32 * 4, &p, lr.pBits, RB_W, RB_H, &r, 4);
                dst = cx_gx_ramq_begin(e->addr, len, e->frame);
                if (!dst) continue;
                encode_copy(dst, x->rbUntiled, w32, e->w, e->h, e->format);
                {
                    u32 j, freeJ = LIVE_MAX;
                    for (j = 0; j < LIVE_MAX && !(x->rbLast[j].data && x->rbLast[j].addr == e->addr); j++)
                        if (!x->rbLast[j].data && freeJ == LIVE_MAX) freeJ = j;
                    if (j == LIVE_MAX && freeJ < LIVE_MAX)
                    {
                        j = freeJ;
                        x->rbLast[j].data = (u8 *)malloc(128 * 1024);
                        x->rbLast[j].addr = e->addr;
                        x->rbLast[j].len = 0;
                    }
                    if (j < LIVE_MAX && x->rbLast[j].data)
                    {
                        if (x->rbLast[j].len == len && !memcmp(x->rbLast[j].data, dst, len) && x->rbStats[2] % 8)
                        {
                            x->rbStats[3]++;
                            continue;
                        }
                        memcpy(x->rbLast[j].data, dst, len);
                        x->rbLast[j].len = len;
                    }
                }
                cx_gx_ramq_commit();
                x->rbStats[0]++;
            }
            x->rbTex[prev]->UnlockRect(0);
        }
        x->rbN[prev] = 0;
    }
    if (!x->liveN) return;
    if (!x->rbUntiled) x->rbUntiled = (u32 *)malloc(512 * 512 * 4);
    for (i = 0; i < 2; i++)
        if (!x->rbTex[i] && FAILED(x->dev->CreateTexture(RB_W, RB_H, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                                         &x->rbTex[i], NULL)))
            x->rbTex[i] = NULL;
    if (!x->rbTex[x->rbCur] || !x->rbUntiled)
    {
        x->liveN = 0;
        return;
    }
    {
        CxGxCopy id;
        IDirect3DPixelShader9 *ps;
        u32 sx = 0, sy = 0, rowH = 0;
        memset(&id, 0, sizeof(id));
        id.format = 6;
        ps = copy_shader(x, &id);
        n = 0;
        for (i = 0; i < x->liveN && ps; i++)
        {
            CopySlot *s = &x->copies[x->live[i]];
            u32 tw = s->half ? s->w / 2 : s->w, th = s->half ? s->h / 2 : s->h, w32, h32;
            D3DVIEWPORT9 vp;
            D3DRECT r;
            D3DPOINT dp;
            PresentVtx q[4];
            float u1, v1;
            if (!s->valid || !s->tex || !tw || !th) continue;
            w32 = (tw + 31) & ~31u;
            h32 = (th + 31) & ~31u;
            if (w32 > 512 || h32 > 512 || copy_bytes(tw, th, s->format) > 128 * 1024) { x->rbStats[1]++; continue; }
            if (sx + w32 > RB_W) { sx = 0; sy += rowH; rowH = 0; }
            if (sy + h32 > RB_H) { x->rbStats[1]++; continue; }
            x->dev->SetRenderTarget(0, x->convert);
            x->dev->SetRenderTarget(1, NULL);
            x->dev->SetDepthStencilSurface(NULL);
            x->efbBound = 0;
            vp.X = vp.Y = 0;
            vp.Width = tw;
            vp.Height = th;
            vp.MinZ = 0.0f;
            vp.MaxZ = 1.0f;
            x->dev->SetViewport(&vp);
            x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
            x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
            set_vs(x, x->vsQuad, x->declPresent);
            x->dev->SetPixelShader(ps);
            x->dev->SetTexture(0, s->tex);
            x->dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            x->dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            x->dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            x->dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            x->dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            u1 = (float)tw / (float)s->texW;
            v1 = (float)th / (float)s->texH;
            q[0].x = -1.0f, q[0].y = 1.0f, q[0].u = 0.0f, q[0].v = 0.0f;
            q[1].x = 1.0f, q[1].y = 1.0f, q[1].u = u1, q[1].v = 0.0f;
            q[2].x = -1.0f, q[2].y = -1.0f, q[2].u = 0.0f, q[2].v = v1;
            q[3].x = 1.0f, q[3].y = -1.0f, q[3].u = u1, q[3].v = v1;
            x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(PresentVtx));
            x->dev->SetTexture(0, x->dummy);
            r.x1 = r.y1 = 0;
            r.x2 = (LONG)w32;
            r.y2 = (LONG)h32;
            dp.x = (LONG)sx;
            dp.y = (LONG)sy;
            x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, x->rbTex[x->rbCur], &dp, 0, 0, NULL, 0.0f, 0, NULL);
            {
                XbGx::RbEntry *e = &x->rbE[x->rbCur][n++];
                e->addr = s->addr;
                e->px = sx;
                e->py = sy;
                e->w = tw;
                e->h = th;
                e->format = s->format;
                e->frame = s->usedVi;
            }
            sx += w32;
            if (h32 > rowH) rowH = h32;
        }
        x->rbN[x->rbCur] = n;
        if (n)
        {
            x->rbFence[x->rbCur] = x->dev->InsertFence();
            if (x->rbStats[2]++ % 120 == 0)
                CX_INFO("[xgx] copies to RAM: %u frames, %u copies sent (%u unchanged, %u this frame), %u without room; applied %u, dropped %u full, %u late",
                        x->rbStats[2], x->rbStats[0], x->rbStats[3], n, x->rbStats[1], g_cxGxRamQStats[0], g_cxGxRamQStats[1], g_cxGxRamQStats[2]);
        }
        x->curPs = NULL;
        invalidate_states(x);
        bind_efb(x);
    }
    x->liveN = 0;
    x->rbCur ^= 1;
}

int g_gxCopyRam = 1;
void xb_gx_copies_to_ram(XbGx *x)
{
    enum { RW = 960, RH = 720 };
    u32 i, n = 0;
    static u32 untiled[RW * RH];
    CxGxCopy id;
    IDirect3DPixelShader9 *ps;
    if (!g_gxCopyRam) return;
    flush(x);
    flush_vs(x);
    memset(&id, 0, sizeof(id));
    id.format = 6;
    ps = copy_shader(x, &id);
    if (!x->shotTex && FAILED(x->dev->CreateTexture(RW, RH, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                                    &x->shotTex, NULL)))
        x->shotTex = NULL;
    if (!x->shotTex || !ps)
    {
        CX_WARN("[xgx] texture copies not written to RAM (read texture %p, shader %p)", x->shotTex, ps);
        return;
    }
    for (i = 0; i < COPY_SLOTS; i++)
    {
        CopySlot *s = &x->copies[i];
        u32 tw, th, bw, bh, bytes, len, k;
        D3DVIEWPORT9 vp;
        D3DRECT r;
        D3DLOCKED_RECT lr;
        PresentVtx q[4];
        float u1, v1;
        if (!s->valid || !s->tex || x->xfbCopies - s->used > 8 || cpu_frames(x) - s->usedVi > 16) continue;
        tw = s->half ? s->w / 2 : s->w;
        th = s->half ? s->h / 2 : s->h;
        if (!tw || !th || tw > CX_EFB_W || th > CX_EFB_H) continue;
        switch (s->format)
        {
        case 0: bw = 8; bh = 8; bytes = 32; break;
        case 1: case 2: case 7: case 8: case 9: case 10: bw = 8; bh = 4; bytes = 32; break;
        case 6: bw = 4; bh = 4; bytes = 64; break;
        default: bw = 4; bh = 4; bytes = 32; break;
        }
        len = ((tw + bw - 1) / bw) * ((th + bh - 1) / bh) * bytes;
        if ((s->addr & g_cxRamMask) >= g_cxRamAlloc || len > g_cxRamAlloc - (s->addr & g_cxRamMask)) continue;
        x->dev->SetRenderTarget(0, x->convert);
        x->dev->SetRenderTarget(1, NULL);
        x->dev->SetDepthStencilSurface(NULL);
        x->efbBound = 0;
        vp.X = vp.Y = 0;
        vp.Width = tw;
        vp.Height = th;
        vp.MinZ = 0.0f;
        vp.MaxZ = 1.0f;
        x->dev->SetViewport(&vp);
        x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        set_vs(x, x->vsQuad, x->declPresent);
        x->dev->SetPixelShader(ps);
        x->dev->SetTexture(0, s->tex);
        x->dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        x->dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        x->dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        x->dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        x->dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        u1 = (float)tw / (float)s->texW;
        v1 = (float)th / (float)s->texH;
        q[0].x = -1.0f, q[0].y = 1.0f, q[0].u = 0.0f, q[0].v = 0.0f;
        q[1].x = 1.0f, q[1].y = 1.0f, q[1].u = u1, q[1].v = 0.0f;
        q[2].x = -1.0f, q[2].y = -1.0f, q[2].u = 0.0f, q[2].v = v1;
        q[3].x = 1.0f, q[3].y = -1.0f, q[3].u = u1, q[3].v = v1;
        x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(PresentVtx));
        x->dev->SetTexture(0, x->dummy);
        r.x1 = r.y1 = 0;
        r.x2 = (LONG)((tw + 31) & ~31u);
        r.y2 = (LONG)((th + 7) & ~7u);
        x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, x->shotTex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
        x->dev->BlockUntilIdle();
        if (FAILED(x->shotTex->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) continue;
        for (k = 0; k < RW * RH * 4; k += 128) __dcbf(k, lr.pBits);
        XGUntileSurface(untiled, RW * 4, NULL, lr.pBits, RW, RH, NULL, 4);
        x->shotTex->UnlockRect(0);
        encode_copy(cx_ram(x->sys, s->addr), untiled, RW, tw, th, s->format);
        n++;
    }
    x->curPs = NULL;
    invalidate_states(x);
    bind_efb(x);
    {
        MEMORYSTATUS ms;
        GlobalMemoryStatus(&ms);
        CX_INFO("[xgx] %u texture copies written to RAM (%u MB free)", n, (u32)(ms.dwAvailPhys >> 20));
    }
}

static void xg_tmem_write(void *user)
{
    XbGx *x = (XbGx *)user;
    if (x->vsN) x->stats.breaks[8]++;
    flush(x);
    flush_vs(x);
}

static void xg_preload(void *user, u32 ramAddr, u32 line)
{
    XbGx *x = (XbGx *)user;
    u32 i, best = COPY_SLOTS;
    PreSlot *ps = NULL;
    if (x->vsN) x->stats.breaks[8]++;
    flush(x);
    flush_vs(x);
    for (i = 0; i < PRE_SLOTS; i++)
        if (x->pre[i].line == line + 1) ps = &x->pre[i];
    if (ramAddr != 0xFFFFFFFFu)
        for (i = 0; i < COPY_SLOTS; i++)
        {
            const CopySlot *c = &x->copies[i];
            if (c->valid && c->tex && c->addr == ramAddr && (best == COPY_SLOTS || c->made >= x->copies[best].made)) best = i;
        }
    x->copyGen++;
    if (best == COPY_SLOTS)
    {
        if (ps)
        {
            retire(x, ps->tex);
            ps->tex = NULL;
            ps->line = 0;
        }
        return;
    }
    if (!ps)
    {
        ps = &x->pre[0];
        for (i = 0; i < PRE_SLOTS; i++)
        {
            if (!x->pre[i].line) { ps = &x->pre[i]; break; }
            if (x->pre[i].stamp < ps->stamp) ps = &x->pre[i];
        }
    }
    {
        CopySlot *c = &x->copies[best];
        IDirect3DTexture9 *old = ps->tex;
        u32 oldW = ps->texW, oldH = ps->texH;
        ps->tex = c->tex;
        ps->texW = c->texW;
        ps->texH = c->texH;
        ps->line = line + 1;
        ps->stamp = ++x->preStamp;
        if (old && oldW == c->texW && oldH == c->texH) c->tex = old;
        else
        {
            retire(x, old);
            c->tex = NULL;
        }
        c->valid = 0;
    }
}

static void xg_copy(void *user, const CxGxCopy *c)
{
    XbGx *x = (XbGx *)user;
    u32 i, slot = 0;
    u64 tCopy0;
    if (x->vsN) x->stats.breaks[10]++;
    flush(x);
    flush_vs(x);
    tCopy0 = now();
    bind_efb(x);
    if (c->toXfb && c->drop)
    {
        if (x->lastXfb < XFB_SLOTS) x->holdXfb = 1;
        for (i = 0; i < XFB_SLOTS; i++)
            if (x->xfb[i].valid && x->xfb[i].addr == c->dest && i != x->lastXfb) x->xfb[i].valid = 0;
        x->stats.xfbDropped++;
    }
    else if (c->toXfb)
    {
        for (i = 0; i < XFB_SLOTS; i++)
            if (x->xfb[i].valid && x->xfb[i].addr == c->dest) break;
        if (i == XFB_SLOTS)
            for (i = 0, slot = 0; i < XFB_SLOTS; i++)
            {
                if (!x->xfb[i].valid)
                {
                    slot = i;
                    break;
                }
                if (x->xfb[i].made < x->xfb[slot].made) slot = i;
            }
        else
            slot = i;
        {
            XfbSlot *s = &x->xfb[slot];
            if (s->tex)
            {
                if (!filter_xfb(x, s->tex, c)) resolve_efb(x, s->tex);
                s->addr = c->dest;
                s->x = c->x;
                s->y = c->y;
                s->w = c->w;
                s->h = c->h;
                s->stride = c->stride;
                s->yScale = c->yScale;
                s->made = ++x->xfbCounter;
                s->valid = 1;
                x->newFrame = 1;
                x->lastXfb = slot;
                x->holdXfb = 0;
            }
        }
        x->stats.xfbCopies++;
        x->xfbCopies++;
    }
    else
    {
        CopySlot *s;
        for (i = 0; i < COPY_SLOTS; i++)
            if (x->copies[i].valid && x->copies[i].addr == c->dest) break;
        if (i == COPY_SLOTS)
            for (i = 0, slot = 0; i < COPY_SLOTS; i++)
            {
                if (!x->copies[i].valid)
                {
                    slot = i;
                    break;
                }
                if (x->copies[i].used < x->copies[slot].used ||
                    (x->copies[i].used == x->copies[slot].used && x->copies[i].made < x->copies[slot].made))
                    slot = i;
            }
        else
            slot = i;
        s = &x->copies[slot];
        {
            u64 tc = now();
            convert_copy(x, s, c);
            slow_check(tc, "EFB copy", c->w, c->h);
        }
        if (s->tex)
        {
            s->addr = c->dest;
            s->x = c->x;
            s->y = c->y;
            s->w = c->w;
            s->h = c->h;
            s->half = c->half;
            s->format = c->format;
            s->used = x->xfbCopies;
            s->usedVi = cpu_frames(x);
            s->made = x->frame;
            s->valid = 1;
            x->copyGen++;
            if (((g_gxCopyLive >> (c->format & 15)) & 1) && x->liveN < LIVE_MAX && !(x->xfbCopies & 3))
            {
                u32 k;
                for (k = 0; k < x->liveN && x->live[k] != slot; k++) {}
                if (k == x->liveN) x->live[x->liveN++] = slot;
            }
        }
        x->stats.efbCopies++;
    }
    x->stats.tCopy += now() - tCopy0;
    if (g_gxLogFrame >= 0 && x->sys->frames - (u64)g_gxLogFrame < 4)
        CX_INFO("[gxlog] copy %s to %08X: %u,%u %ux%u format %u intensity %u depth %u half %u clear %u (colour %08X z %06X, updates c%u a%u z%u), filter %u/%u/%u gamma %u",
                c->toXfb ? "xfb" : "tex", c->dest, c->x, c->y, c->w, c->h, c->format, c->intensity, c->depth, c->half, c->clear,
                c->clearColor, c->clearZ, c->colorUpdate, c->alphaUpdate, c->zUpdate, c->filtP, c->filtC, c->filtN, c->gamma);
    if (c->clear && !g_gxCopyNoClear)
    {
        D3DRECT r;
        DWORD flags = 0;
        r.x1 = (LONG)c->x;
        r.y1 = (LONG)c->y;
        r.x2 = (LONG)(c->x + c->w);
        r.y2 = (LONG)(c->y + c->h);
        int quad = g_gxClearQuad && c->colorUpdate != c->alphaUpdate && x->vsSolid && x->psSolid;
        if ((c->colorUpdate || c->alphaUpdate) && !quad) flags |= D3DCLEAR_TARGET;
        if (c->zUpdate) flags |= D3DCLEAR_ZBUFFER;
        if (quad)
        {
            float col[4];
            PresentVtx v[4];
            col[0] = ((c->clearColor >> 16) & 0xFF) / 255.0f;
            col[1] = ((c->clearColor >> 8) & 0xFF) / 255.0f;
            col[2] = (c->clearColor & 0xFF) / 255.0f;
            col[3] = (c->clearColor >> 24) / 255.0f;
            memset(v, 0, sizeof(v));
            v[0].x = (float)r.x1, v[0].y = (float)r.y1, v[1].x = (float)r.x2, v[1].y = (float)r.y1;
            v[2].x = (float)r.x1, v[2].y = (float)r.y2, v[3].x = (float)r.x2, v[3].y = (float)r.y2;
            x->dev->SetRenderTarget(1, NULL);
            x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
            x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, c->colorUpdate ? 7u : 8u);
            x->dev->SetVertexDeclaration(x->declPresent);
            x->dev->SetVertexShader(x->vsSolid);
            x->dev->SetPixelShader(x->psSolid);
            x->dev->SetPixelShaderConstantF(0, col, 1);
            x->psShadowOk = 0;
            x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(PresentVtx));
            x->dev->SetRenderTarget(1, x->efbZColor);
            x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
            x->curPs = NULL;
            x->curVs = NULL;
            x->curDecl = NULL;
            invalidate_states(x);
        }
        if (flags)
        {
            x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            x->dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            if (c->zUpdate)
            {
                x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                x->dev->SetRenderTarget(1, NULL);
                x->dev->SetRenderTarget(0, x->efbZColor);
                x->dev->Clear(1, &r, D3DCLEAR_TARGET, 0xFF000000u | (c->clearZ & 0xFFFFFF), 1.0f, 0);
                x->dev->SetRenderTarget(0, x->efbColor);
            }
            if (!g_gxZBlendOld) x->dev->SetRenderTarget(1, NULL);
            else if (c->zUpdate) x->dev->SetRenderTarget(1, x->efbZColor);
            x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, (c->colorUpdate ? 7u : 0u) | (c->alphaUpdate ? 8u : 0u));
            x->dev->Clear(1, &r, flags, c->clearColor, (float)c->clearZ / 16777215.0f, 0);
            x->dev->SetRenderTarget(1, x->efbZColor);
            x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
            invalidate_states(x);
        }
    }
    if (c->toXfb && (x->liveN || x->rbN[0] || x->rbN[1])) live_readback(x);
}

int xb_gx_new_frame(XbGx *x) { return x && x->newFrame; }

static u8 yuv_clamp(s32 v) { return (u8)(v < 0 ? 0 : v > 255 ? 255 : v); }

void xb_gx_present_ram(XbGx *x, u32 xfbAddr, void (*overlay)(void *user), void *user)
{
    u32 w = g_xbRamXfbW, h = g_xbRamXfbH, lineBytes = g_xbRamXfbLine, addr = xfbAddr & g_cxRamMask, y, k;
    XfbSlot *r = &x->xfb[XFB_SLOTS];
    D3DLOCKED_RECT lr;
    if (w > CX_EFB_W) w = CX_EFB_W;
    if (h > CX_EFB_H) h = CX_EFB_H;
    x->ramShow = 2;
    if (w && h && lineBytes >= w * 2 && addr + lineBytes * h <= g_cxRamAlloc)
    {
        if (!r->tex && (FAILED(x->dev->CreateTexture(CX_EFB_W, CX_EFB_H, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &r->tex, NULL)) || !r->tex))
            r->tex = NULL;
        if (r->tex)
        {
            flush(x);
            flush_vs(x);
            x->dev->BlockUntilIdle();
            if (SUCCEEDED(r->tex->LockRect(0, &lr, NULL, 0)))
            {
                for (y = 0; y < h; y++)
                {
                    const u8 *src = x->sys->bus.ram + addr + y * lineBytes;
                    u32 *d = (u32 *)((u8 *)lr.pBits + y * lr.Pitch);
                    for (k = 0; k < w; k += 2, src += 4)
                    {
                        s32 y0 = (src[0] - 16) * 298, y1 = (src[2] - 16) * 298, u = src[1] - 128, v = src[3] - 128;
                        s32 cr = 409 * v + 128, cg = -100 * u - 208 * v + 128, cb = 516 * u + 128;
                        d[k] = 0xFF000000u | ((u32)yuv_clamp((y0 + cr) >> 8) << 16) | ((u32)yuv_clamp((y0 + cg) >> 8) << 8) |
                               yuv_clamp((y0 + cb) >> 8);
                        d[k + 1] = 0xFF000000u | ((u32)yuv_clamp((y1 + cr) >> 8) << 16) | ((u32)yuv_clamp((y1 + cg) >> 8) << 8) |
                                   yuv_clamp((y1 + cb) >> 8);
                    }
                }
                r->tex->UnlockRect(0);
                r->x = r->y = 0;
                r->w = w;
                r->h = h;
                r->addr = addr;
                x->ramShow = 1;
            }
        }
    }
    xb_gx_present(x, xfbAddr, overlay, user);
}

int xb_gx_test_readback(XbGx *x, u32 w, u32 h, u32 *argb, u32 *depth)
{
    enum { RW = 960, RH = 720 };
    static u32 untiled[RW * RH];
    int pass;
    flush(x);
    flush_vs(x);
    if (!w || !h || w > CX_EFB_W || h > CX_EFB_H) return -1;
    if (!x->shotTex && FAILED(x->dev->CreateTexture(RW, RH, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                                    &x->shotTex, NULL)))
        x->shotTex = NULL;
    if (!x->shotTex) return -1;
    for (pass = 0; pass < 2; pass++)
    {
        u32 *out = pass ? depth : argb, k, row, col;
        D3DRECT r;
        D3DLOCKED_RECT lr;
        if (!out) continue;
        bind_efb(x);
        r.x1 = r.y1 = 0;
        r.x2 = (LONG)((w + 31) & ~31u);
        r.y2 = (LONG)((h + 7) & ~7u);
        x->dev->Resolve(pass ? D3DRESOLVE_RENDERTARGET1 : D3DRESOLVE_RENDERTARGET0, &r, x->shotTex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
        x->dev->BlockUntilIdle();
        if (FAILED(x->shotTex->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) return -1;
        for (k = 0; k < RW * RH * 4; k += 128) __dcbf(k, lr.pBits);
        XGUntileSurface(untiled, RW * 4, NULL, lr.pBits, RW, RH, NULL, 4);
        x->shotTex->UnlockRect(0);
        for (row = 0; row < h; row++)
            for (col = 0; col < w; col++)
            {
                u32 v = untiled[row * RW + col];
                out[row * w + col] = pass ? (v & 0xFFFFFF) : v;
            }
    }
    return 0;
}

void xb_gx_request_shot(XbGx *x, const char *path)
{
    strncpy(x->shotPath, path, sizeof(x->shotPath) - 1);
    x->shotPath[sizeof(x->shotPath) - 1] = 0;
}

static void save_shot(XbGx *x)
{
    enum { W = 960, H = 720 };
    D3DRECT r;
    D3DLOCKED_RECT lr;
    u32 *untiled, y, i, rowBytes = W * 3;
    u8 header[54], *row;
    FILE *f;
    const char *path = x->shotPath;
    if (!x->shotTex && FAILED(x->dev->CreateTexture(W, H, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                                    &x->shotTex, NULL)))
        x->shotTex = NULL;
    if (!x->shotTex) goto done;
    r.x1 = 160;
    r.y1 = 0;
    r.x2 = 160 + W;
    r.y2 = H;
    x->dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, x->shotTex, NULL, 0, 0, NULL, 0.0f, 0, NULL);
    x->dev->BlockUntilIdle();
    if (FAILED(x->shotTex->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) goto done;
    for (i = 0; i < W * H * 4; i += 128) __dcbf(i, lr.pBits);
    untiled = (u32 *)malloc(W * H * 4);
    row = (u8 *)malloc(rowBytes);
    f = untiled && row ? fopen(path, "wb") : NULL;
    if (f)
    {
        XGUntileSurface(untiled, W * 4, NULL, lr.pBits, W, H, NULL, 4);
        memset(header, 0, sizeof(header));
        header[0] = 'B';
        header[1] = 'M';
#define PUT32(o, v) do { header[o] = (u8)(v); header[o + 1] = (u8)((v) >> 8); header[o + 2] = (u8)((v) >> 16); header[o + 3] = (u8)((v) >> 24); } while (0)
        PUT32(2, 54 + rowBytes * H);
        PUT32(10, 54);
        PUT32(14, 40);
        PUT32(18, W);
        PUT32(22, H);
        header[26] = 1;
        header[28] = 24;
        PUT32(34, rowBytes * H);
#undef PUT32
        fwrite(header, 1, sizeof(header), f);
        for (y = 0; y < H; y++)
        {
            const u32 *src = untiled + (H - 1 - y) * W;
            u32 k;
            for (k = 0; k < W; k++)
            {
                row[k * 3] = (u8)src[k];
                row[k * 3 + 1] = (u8)(src[k] >> 8);
                row[k * 3 + 2] = (u8)(src[k] >> 16);
            }
            fwrite(row, 1, rowBytes, f);
        }
        fclose(f);
        CX_INFO("[xgx] picture written to %s", path);
    }
    free(untiled);
    free(row);
    x->shotTex->UnlockRect(0);
done:
    x->shotPath[0] = 0;
}

void xb_gx_present(XbGx *x, u32 xfbAddr, void (*overlay)(void *user), void *user)
{
    u64 tPres0 = now();
    s_frameBatch = 0;
    u32 addr = xfbAddr & g_cxRamMask, i, best = XFB_SLOTS;
    if (x->vsN) x->stats.breaks[11]++;
    flush(x);
    flush_vs(x);
    u32 used[XFB_SLOTS], nUsed = 0, line[XFB_SLOTS], col[XFB_SLOTS], picH = 0, picW = 0, k, j;
    for (i = 0; i < XFB_SLOTS; i++)
    {
        const XfbSlot *t = &x->xfb[i];
        u32 stride = g_gxXfbStride && t->stride >= t->w * 2 ? t->stride : ((t->w * 2 + 31) & ~31u), off = t->addr - addr, c;
        if (!t->valid || !stride || off >= stride * 576) continue;
        c = (off % stride) / 2;
        if (!g_gxXfbStride && c) continue;
        if ((off % stride) & 1 || c + t->w > stride / 2) continue;
        if (nUsed && x->xfb[used[0]].w != t->w && (!g_gxXfbStride || x->xfb[used[0]].stride != t->stride || !t->stride)) continue;
        used[nUsed] = i;
        col[nUsed] = c;
        line[nUsed++] = off / stride;
    }
    for (k = 1; k < nUsed; k++)
        for (j = k; j > 0 && x->xfb[used[j]].made < x->xfb[used[j - 1]].made; j--)
        {
            u32 a = used[j], b = line[j];
            used[j] = used[j - 1], line[j] = line[j - 1];
            used[j - 1] = a, line[j - 1] = b;
        }
    if (nUsed > 1)
    {
        u32 top = 0, n = 0;
        for (k = 1; k < nUsed; k++)
            if (line[k] < line[top]) top = k;
        top = line[top] + x->xfb[used[top]].h;
        for (k = 0; k < nUsed; k++)
            if (line[k] < top) used[n] = used[k], col[n] = col[k], line[n++] = line[k];
        nUsed = n;
    }
    for (k = 0; k < nUsed; k++)
    {
        if (line[k] + x->xfb[used[k]].h > picH) picH = line[k] + x->xfb[used[k]].h;
        if (col[k] + x->xfb[used[k]].w > picW) picW = col[k] + x->xfb[used[k]].w;
    }
    {
        static u32 lastViW, lastViH, lastN, lastPicH, lastCopyH;
        u32 vw = g_xbViW, vh = g_xbViH, ch = nUsed ? x->xfb[used[0]].h : 0;
        if (vw != lastViW || vh != lastViH || nUsed != lastN || picH != lastPicH || ch != lastCopyH)
        {
            CX_INFO("[xgx] picture: VI %ux%u, %u copies, %u lines (first copy %ux%u at line %u), frame %llu", vw, vh, nUsed, picH,
                    nUsed ? x->xfb[used[0]].w : 0, ch, nUsed ? line[0] : 0, (unsigned long long)x->sys->frames);
            lastViW = vw, lastViH = vh, lastN = nUsed, lastPicH = picH, lastCopyH = ch;
        }
    }
    if (nUsed == 1 && line[0] && !col[0]) nUsed = 0;
    if (nUsed == 1 && col[0])
    {
        u32 viW = x->xfb[used[0]].stride / 2;
        if (picW < viW) picW = viW;
        if (picH < g_xbViH && g_xbViH <= 576) picH = g_xbViH;
    }
    if (x->holdXfb && x->lastXfb < XFB_SLOTS && x->xfb[x->lastXfb].valid)
    {
        used[0] = x->lastXfb;
        line[0] = col[0] = 0;
        picH = x->xfb[x->lastXfb].h;
        picW = x->xfb[x->lastXfb].w;
        nUsed = 1;
    }
    if (!nUsed)
    {
        for (i = 0; i < XFB_SLOTS; i++)
            if (x->xfb[i].valid && (best == XFB_SLOTS || x->xfb[i].made > x->xfb[best].made)) best = i;
        if (best < XFB_SLOTS)
        {
            used[0] = best;
            line[0] = col[0] = 0;
            picH = x->xfb[best].h;
            picW = x->xfb[best].w;
            nUsed = 1;
        }
    }
    if (x->ramShow)
    {
        nUsed = 0;
        if (x->ramShow == 1)
        {
            used[0] = XFB_SLOTS;
            line[0] = col[0] = 0;
            picH = x->xfb[XFB_SLOTS].h;
            picW = x->xfb[XFB_SLOTS].w;
            nUsed = 1;
        }
        x->ramShow = 0;
    }
    u32 clipH = 0;
    if (g_gxViCrop && nUsed > 1 && g_xbViH >= 200 && g_xbViH <= 576 && picH > g_xbViH + 1)
    {
        picH = clipH = g_xbViH;
    }
    x->dev->SetRenderTarget(1, NULL);
    x->dev->SetRenderTarget(0, x->backBuffer);
    x->dev->SetDepthStencilSurface(NULL);
    x->efbBound = 0;
    x->dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    x->dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
    for (k = 0; k < nUsed; k++)
    {
        const XfbSlot *s = &x->xfb[used[k]];
        float u0 = (float)s->x / CX_EFB_W, v0 = (float)s->y / CX_EFB_H;
        float u1 = (float)(s->x + s->w) / CX_EFB_W, v1 = (float)(s->y + s->h) / CX_EFB_H;
        float shownH = (float)s->h, partH = (float)s->h;
        if (clipH)
        {
            if (line[k] >= clipH) continue;
            if (line[k] + s->h > clipH)
            {
                partH = shownH = (float)(clipH - line[k]);
                v1 = ((float)s->y + shownH) / CX_EFB_H;
            }
        }
        if (g_gxViCrop && nUsed == 1 && used[k] < XFB_SLOTS && s->yScale > 0.0f)
        {
            float lines = 1.0f + (float)(s->h - 1) * s->yScale, vi = (float)g_xbViH;
            if (vi >= 200.0f && lines > vi + 1.0f)
            {
                shownH = (float)s->h * vi / lines;
                v1 = ((float)s->y + shownH) / CX_EFB_H;
            }
        }
        float zk = (float)s_view.zoom / 100.0f, pw = (s_view.stretch ? 1280.0f : 960.0f) * zk, ph = 720.0f * zk;
        float px = (1280.0f - pw) * 0.5f + (float)s_view.offsetX, py = (720.0f - ph) * 0.5f + (float)s_view.offsetY;
        py += ph * (float)line[k] / (float)picH;
        ph = ph * partH / (float)picH;
        if (picW > s->w)
        {
            px += pw * (float)col[k] / (float)picW;
            pw = pw * (float)s->w / (float)picW;
        }
        float gamma = s_view.brightness == 2 ? 0.7f : s_view.brightness == 1 ? 0.85f : 1.0f;
        DWORD filt = s_view.filter ? D3DTEXF_POINT : D3DTEXF_LINEAR;
        IDirect3DPixelShader9 *ps = display_shader(x);
        float k4[16] = {
            1.0f / CX_EFB_W, 1.0f / CX_EFB_H, (float)CX_EFB_W, (float)CX_EFB_H,
            u1, v1, (float)s->w, shownH,
            (float)(s->h > 300 ? shownH * 0.5f : shownH), gamma, 0, 0,
            u0, v0, 0, 0,
        };
        PresentVtx q[4];
        q[0].x = px, q[0].y = py, q[0].u = u0, q[0].v = v0;
        q[1].x = px + pw, q[1].y = py, q[1].u = u1, q[1].v = v0;
        q[2].x = px, q[2].y = py + ph, q[2].u = u0, q[2].v = v1;
        q[3].x = px + pw, q[3].y = py + ph, q[3].u = u1, q[3].v = v1;
        x->psShadowOk = 0;
        if (ps) x->dev->SetPixelShaderConstantF(0, k4, 4);
        else
        {
            float g4[4] = { gamma, 0, 0, 0 };
            x->dev->SetPixelShaderConstantF(0, g4, 1);
        }
        set_vs(x, x->vsPresent, x->declPresent);
        x->dev->SetPixelShader(ps ? ps : x->psPresent);
        x->dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        x->dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        x->dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        x->dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        x->dev->SetTexture(0, s->tex);
        x->dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        x->dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        x->dev->SetSamplerState(0, D3DSAMP_MINFILTER, filt);
        x->dev->SetSamplerState(0, D3DSAMP_MAGFILTER, filt);
        x->dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(PresentVtx));
        x->dev->SetTexture(0, x->dummy);
    }
    if (nUsed && x->shotPath[0]) save_shot(x);
    if (overlay) overlay(user);
    for (i = 0; i < 8; i++) x->dev->SetTexture(i, x->dummy);
    {
        u64 tp = now();
        x->dev->SetRenderState(D3DRS_PRESENTINTERVAL, s_view.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE);
        if (s_view.vsync) x->dev->SetRenderState(D3DRS_PRESENTIMMEDIATETHRESHOLD, s_view.vsync == 2 ? 0 : 10);
        x->dev->Present(NULL, NULL, NULL, NULL);
        x->stats.tSwap += now() - tp;
        slow_check(tp, "present", x->frame, 0);
    }
    x->newFrame = 0;
    x->stats.tPresent += now() - tPres0;
    x->vsConstLost = 1;
    x->psShadowOk = 0;
    x->fetchBoundValid = 0;
    x->frame++;
    x->stats.presents++;
    invalidate_states(x);
    {
        static u32 stage;
        u32 lowAge = 0, freeMb = 0;
        if (g_gxTexLowMb && !(x->frame & 31))
        {
            MEMORYSTATUS ms;
            GlobalMemoryStatus(&ms);
            freeMb = (u32)(ms.dwAvailPhys >> 20);
            if (freeMb >= (u32)g_gxTexLowMb) stage = 0;
            else
            {
                lowAge = stage ? 4 : 60;
                stage++;
                x->lowMemPasses++;
            }
        }
        if (lowAge)
        {
            std::map<u64, TexEntry>::iterator it = x->textures.begin();
            u32 dropped = 0;
            while (it != x->textures.end())
            {
                if (x->frame - it->second.used > lowAge)
                {
                    retire(x, it->second.tex);
                    if (x->lastTextureEntry == &it->second)
                    {
                        x->lastTextureEntry = NULL;
                        x->lastTextureKey = 0;
                    }
                    x->textures.erase(it++);
                    x->stats.textureCacheEvictions++;
                    dropped++;
                }
                else
                    ++it;
            }
            x->stats.textureCacheEntries = (u32)x->textures.size();
            if (x->lowMemPasses <= 8 || !(x->lowMemPasses & 63))
                CX_INFO("[xgx] low memory (%u MB free): %u textures not drawn for %u presents dropped, %u kept", freeMb, dropped,
                        lowAge, (u32)x->textures.size());
            if (dropped) x->garbageNow = 1;
        }
    }
    if (x->textures.size() > MAX_TEXTURES)
    {
        std::map<u64, TexEntry>::iterator it = x->textures.begin();
        while (it != x->textures.end())
        {
            if (x->frame - it->second.used > 60)
            {
                retire(x, it->second.tex);
                if (x->lastTextureEntry == &it->second)
                {
                    x->lastTextureEntry = NULL;
                    x->lastTextureKey = 0;
                }
                x->textures.erase(it++);
                x->stats.textureCacheEvictions++;
            }
            else
                ++it;
        }
        x->stats.textureCacheEntries = (u32)x->textures.size();
    }
    if (x->garbage.size() > 256 || x->garbageBytes > GARBAGE_BYTES || (x->garbage.size() && (x->garbageNow || !(x->frame & 63))))
    {
        size_t k;
        u64 tb = now();
        x->dev->BlockUntilIdle();
        slow_check(tb, "waiting for the GPU (releases)", (u32)x->garbage.size(), 0);
        for (k = 0; k < x->garbage.size(); k++) x->garbage[k]->Release();
        x->garbage.clear();
        x->garbageNow = 0;
        x->garbageBytes = 0;
    }
}

static IDirect3DTexture9 *make_dummy(IDirect3DDevice9 *dev)
{
    IDirect3DTexture9 *t = NULL;
    D3DLOCKED_RECT lr;
    int y;
    if (FAILED(dev->CreateTexture(4, 4, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL)) || !t) return NULL;
    if (SUCCEEDED(t->LockRect(0, &lr, NULL, 0)))
    {
        for (y = 0; y < 4; y++) memset((u8 *)lr.pBits + y * lr.Pitch, 0xFF, 16);
        t->UnlockRect(0);
    }
    return t;
}

XbGx *xb_gx_create(CxSystem *sys, IDirect3DDevice9 *dev)
{
    static const D3DVERTEXELEMENT9 decl[] = {
        { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
        { 0, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1 },
        { 0, 48, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 0, 60, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
        { 0, 72, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
        { 0, 84, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
        { 0, 96, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
        { 0, 108, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5 },
        { 0, 120, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 6 },
        { 0, 132, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 7 },
        { 0, 144, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 9 },
        D3DDECL_END()
    };
    static const D3DVERTEXELEMENT9 declPresent[] = {
        { 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 8, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
    };
    D3DSURFACE_PARAMETERS sp;
    XbGx *x = new XbGx;
    u32 i;
    int xfbOk;
    x->sys = sys;
    x->dev = dev;
    x->backBuffer = x->efbColor = x->efbDepth = x->efbZColor = x->convert = NULL;
    x->copySrc = NULL;
    x->copySrcZ = NULL;
    x->copySrcZA = NULL;
    x->vsQuad = NULL;
    x->decl = x->declPresent = NULL;
    x->shotTex = NULL;
    x->xfbCopies = 0;
    x->lowMemPasses = x->garbageNow = x->garbageBytes = 0;
    x->shotPath[0] = 0;
    x->batchN = 0;
    x->batch = (CxGxVertex *)malloc(BATCH_VERTICES * sizeof(CxGxVertex));
    x->vsN = x->vsNI = 0;
    x->vsKey = 0;
    x->vsStride = 16;
    x->vsShader = NULL;
    x->vsDecl = NULL;
    x->vsConstLost = 1;
    x->psShadowOk = 0;
    x->curVs = NULL;
    x->curDecl = NULL;
    x->fence = 0;
    x->probeCount = 0;
    memset(&x->vsPipe, 0, sizeof(x->vsPipe));
    memset(x->psCache, 0, sizeof(x->psCache));
    x->lastVsHash = 0;
    x->lastVs = NULL;
    x->fetchBatch = 0;
    x->fetchKey = 0;
    x->fetchArrays = 0;
    x->fetchDecl = NULL;
    x->ramGpu = x->ramRunEnd = NULL;
    x->fetchBoundValid = 0;
    memset(x->fetchHdrSel, 0, sizeof(x->fetchHdrSel));
    x->palN = 0;
    x->palPn = -1;
    x->mergeBatch = 0;
    x->mergedDraws = 0;
    x->copyGen = 0;
    for (i = 0; i < 8; i++) x->bound[i].valid = 0;
    x->vsV = (float *)malloc(VS_BATCH_VERTICES * 16 * 16);
    x->vsI = (u16 *)malloc(VS_BATCH_INDICES * sizeof(u16));
    x->bV = x->vsV;
    x->bI = x->vsI;
    x->ringV = NULL;
    x->ringI = NULL;
    x->dlcV = NULL;
    x->dlcI = NULL;
    x->store = NULL;
    x->dummy = NULL;
    x->xfbCounter = 0;
    x->lastXfb = XFB_SLOTS;
    x->holdXfb = 0;
    x->ramShow = 0;
    x->frame = 0;
    x->lastTextureKey = 0;
    x->lastTextureEntry = NULL;
    x->efbBound = 0;
    x->newFrame = 0;
    memset(x->copies, 0, sizeof(x->copies));
    memset(x->pre, 0, sizeof(x->pre));
    memset(x->rbTex, 0, sizeof(x->rbTex));
    memset(x->rbN, 0, sizeof(x->rbN));
    memset(x->rbStats, 0, sizeof(x->rbStats));
    memset(x->rbLast, 0, sizeof(x->rbLast));
    x->rbCur = 0;
    x->liveN = 0;
    x->rbUntiled = NULL;
    cx_gx_ramq_reset();
    x->preStamp = 0;
    memset(x->xfb, 0, sizeof(x->xfb));
    memset(&x->stats, 0, sizeof(x->stats));
    invalidate_states(x);
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &x->backBuffer);
    memset(&sp, 0, sizeof(sp));
    sp.Base = EDRAM_EFB_COLOR;
    sp.HierarchicalZBase = 0xFFFFFFFF;
    dev->CreateRenderTarget(CX_EFB_W, CX_EFB_H, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &x->efbColor, &sp);
    sp.Base = EDRAM_EFB_DEPTH;
    sp.HierarchicalZBase = 0xFFFFFFFF;
    dev->CreateDepthStencilSurface(CX_EFB_W, CX_EFB_H, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &x->efbDepth, &sp);
    sp.HierarchicalZBase = 0xFFFFFFFF;
    sp.Base = EDRAM_EFB_ZCOLOR;
    dev->CreateRenderTarget(CX_EFB_W, CX_EFB_H, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &x->efbZColor, &sp);
    sp.Base = EDRAM_CONVERT;
    dev->CreateRenderTarget(CX_EFB_W, CX_EFB_H, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &x->convert, &sp);
    if (FAILED(dev->CreateTexture(CX_EFB_W, CX_EFB_H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &x->copySrc, NULL))) x->copySrc = NULL;
    if (g_gxZResolve && SUCCEEDED(dev->CreateTexture(CX_EFB_W, CX_EFB_H, 1, 0, D3DFMT_D24S8, D3DPOOL_DEFAULT, &x->copySrcZ, NULL)) && x->copySrcZ)
    {
        x->copySrcZA = new D3DTexture;
        XGSetTextureHeader(CX_EFB_W, CX_EFB_H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, 0, 0, CX_EFB_W * 4, x->copySrcZA, NULL, NULL);
        XGOffsetBaseTextureAddress(x->copySrcZA, (void *)(x->copySrcZ->Format.BaseAddress << GPU_TEXTURE_ADDRESS_SHIFT), NULL);
    }
    else x->copySrcZ = NULL;
    g_cxPsDepthOut = x->copySrcZA ? 0 : 1;
    g_cxPsNoDepth = (g_gxDebug & 2) != 0;
    g_cxPsDepthViz = (g_gxDebug & 8) != 0;
    g_cxPsBatchViz = (g_gxDebug & 16) != 0;
    x->vsQuad = compile_vs(dev, "struct VIO { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
                                "VIO main(float2 xy : POSITION, float2 uv : TEXCOORD0) { VIO o; o.pos = float4(xy, 0.0, 1.0); o.uv = uv; return o; }\n");
    dev->CreateVertexDeclaration(decl, &x->decl);
    dev->CreateVertexDeclaration(declPresent, &x->declPresent);
    x->vs = compile_vs(dev, s_vsSource, &x->vsCode);
    x->vsPresent = compile_vs(dev, s_vsPresentSource);
    x->psPresent = compile_ps(dev, s_psPresentSource);
    x->psFallback = compile_ps(dev, s_psFallbackSource);
    x->vsSolid = compile_vs(dev, s_vsSolidSource);
    x->psSolid = compile_ps(dev, s_psSolidSource);
    x->dummy = make_dummy(dev);
    for (i = 0; i < XFB_SLOTS; i++)
        if (FAILED(dev->CreateTexture(CX_EFB_W, CX_EFB_H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &x->xfb[i].tex, NULL)))
            x->xfb[i].tex = NULL;
    xfbOk = 1;
    for (i = 0; i < XFB_SLOTS; i++)
        if (!x->xfb[i].tex) xfbOk = 0;
    if (!x->batch || !x->vsV || !x->vsI || !x->efbColor || !x->efbDepth || !x->efbZColor || !x->convert || !x->vsQuad || !x->decl || !x->declPresent || !x->vs || !x->vsPresent || !x->psPresent ||
        !x->psFallback || !x->dummy || !x->copySrc || !xfbOk)
    {
        CX_ERROR("[xgx] initialisation failed (target %p depth %p vs %p ps %p)", (void *)x->efbColor, (void *)x->efbDepth,
                 (void *)x->vs, (void *)x->psPresent);
        xb_gx_free(x);
        return NULL;
    }
    for (i = 0; i < 8; i++) dev->SetTexture(i, x->dummy);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderTarget(0, x->efbZColor);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFFFFFFFF, 1.0f, 0);
    bind_efb(x);
    dev->SetRenderTarget(1, NULL);
    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
    dev->SetRenderTarget(1, x->efbZColor);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    x->be.user = x;
    x->be.draw = xg_draw;
    x->be.copy = xg_copy;
    x->be.drawVs = g_gxCpuTransform ? NULL : xg_draw_vs;
    x->be.tmemWrite = xg_tmem_write;
    x->be.preload = xg_preload;
    x->be.vsBegin = g_gxCpuTransform ? NULL : xg_vs_begin;
    x->be.vsFetchBegin = g_gxCpuTransform ? NULL : xg_vs_fetch_begin;
    x->be.vsEnd = g_gxCpuTransform ? NULL : xg_vs_end;
    x->be.dlStore = g_gxCpuTransform ? NULL : xg_dl_store;
    x->be.dlDraw = g_gxCpuTransform ? NULL : xg_dl_draw;
    x->be.dlGen = xg_dl_gen;
    x->be.dlPaused = xg_dl_paused;
    x->be.tmemLoaded = NULL;
    x->dlcV = NULL;
    x->dlcI = NULL;
    x->dlcHv = x->dlcHi = x->dlcGen = 0;
    x->dlcFullAt = x->dlcPauseUntil = 0;
    x->store = xb_ss_create(g_gxShaderAsync);
    x->skipped = 0;
    sys->softGpu = 0;
    sys->gxBackend = &x->be;
    CX_INFO("[xgx] Xenos renderer ready (EFB %ux%u in EDRAM)", CX_EFB_W, CX_EFB_H);
    return x;
}

void xb_gx_free(XbGx *x)
{
    u32 i;
    if (!x) return;
    if (x->sys->gxBackend == &x->be) x->sys->gxBackend = NULL;
    x->dev->SetRenderTarget(1, NULL);
    x->dev->SetRenderTarget(0, x->backBuffer);
    x->dev->SetDepthStencilSurface(NULL);
    for (i = 0; i < 8; i++) x->dev->SetTexture(i, NULL);
    x->dev->SetPixelShader(NULL);
    x->dev->SetVertexShader(NULL);
    x->dev->SetVertexDeclaration(NULL);
    x->dev->SetStreamSource(0, NULL, 0, 0);
    for (i = 1; i < 13; i++) x->dev->SetStreamSource(i, NULL, 0, 0);
    x->dev->SetIndices(NULL);
    if (g_xbExitStep) g_xbExitStep("gx: GPU idle");
    {
        DWORD f = x->dev->InsertFence(), t0 = GetTickCount();
        while (x->dev->IsFencePending(f) && GetTickCount() - t0 < 2000) Sleep(1);
        if (x->dev->IsFencePending(f))
        {
            CX_ERROR("[xgx] the GPU did not finish its work in 2 s");
            if (g_xbExitStep) g_xbExitStep("gx: GPU HUNG");
        }
        else x->dev->BlockUntilIdle();
    }
    if (g_xbExitStep) g_xbExitStep("gx: textures");
    s_onePs = NULL;
    {
        std::map<u64, TexEntry>::iterator it;
        for (it = x->textures.begin(); it != x->textures.end(); ++it)
            if (it->second.tex) it->second.tex->Release();
    }
    {
        std::map<u64, ShaderRef>::iterator it;
        for (it = x->shaders.begin(); it != x->shaders.end(); ++it)
            if (it->second.sh) ((IDirect3DPixelShader9 *)it->second.sh)->Release();
    }
    {
        std::map<IDirect3DPixelShader9 *, IDirect3DVertexShader9 *>::iterator it;
        for (it = x->vsByPs.begin(); it != x->vsByPs.end(); ++it) it->second->Release();
    }
    for (i = 0; i < x->garbage.size(); i++) x->garbage[i]->Release();
    {
        std::map<u64, ShaderRef>::iterator it;
        for (it = x->fshaders.begin(); it != x->fshaders.end(); ++it)
            if (it->second.sh) ((IDirect3DVertexShader9 *)it->second.sh)->Release();
    }
    if (x->fetchDecl) x->fetchDecl->Release();
    free(x->ramGpu);
    free(x->ramRunEnd);
    for (i = 0; i < COPY_SLOTS; i++)
        if (x->copies[i].tex) x->copies[i].tex->Release();
    for (i = 0; i < PRE_SLOTS; i++)
        if (x->pre[i].tex) x->pre[i].tex->Release();
    for (i = 0; i <= XFB_SLOTS; i++)
        if (x->xfb[i].tex) x->xfb[i].tex->Release();
    if (x->dummy) x->dummy->Release();
    if (x->shotTex) x->shotTex->Release();
    for (i = 0; i < 2; i++)
        if (x->rbTex[i]) x->rbTex[i]->Release();
    free(x->rbUntiled);
    for (i = 0; i < LIVE_MAX; i++) free(x->rbLast[i].data);
    if (g_xbExitStep) g_xbExitStep("gx: buffers");
    free(x->batch);
    free(x->vsV);
    free(x->vsI);
    if (g_xbExitStep) g_xbExitStep("gx: physical memory");
    if (x->ringV) XPhysicalFree(x->ringV);
    if (x->ringI) XPhysicalFree(x->ringI);
    if (x->dlcV) XPhysicalFree(x->dlcV);
    if (x->dlcI) XPhysicalFree(x->dlcI);
    {
        std::map<u64, ShaderRef>::iterator it;
        for (it = x->vshaders.begin(); it != x->vshaders.end(); ++it)
            if (it->second.sh) ((IDirect3DVertexShader9 *)it->second.sh)->Release();
    }
    if (g_xbExitStep) g_xbExitStep("gx: shader store");
    xb_ss_free(x->store);
    {
        std::map<u32, IDirect3DVertexDeclaration9 *>::iterator it;
        for (it = x->vdecls.begin(); it != x->vdecls.end(); ++it)
            if (it->second) it->second->Release();
    }
    if (x->psPresent) x->psPresent->Release();
    if (x->psSolid) x->psSolid->Release();
    if (x->vsSolid) x->vsSolid->Release();
    {
        std::map<int, IDirect3DPixelShader9 *>::iterator d;
        for (d = x->psDisplay.begin(); d != x->psDisplay.end(); ++d)
            if (d->second) d->second->Release();
        x->psDisplay.clear();
    }
    if (x->psFallback) x->psFallback->Release();
    if (x->vs) x->vs->Release();
    if (x->vsPresent) x->vsPresent->Release();
    if (x->decl) x->decl->Release();
    if (x->declPresent) x->declPresent->Release();
    if (x->efbColor) x->efbColor->Release();
    if (x->efbZColor) x->efbZColor->Release();
    if (x->convert) x->convert->Release();
    if (x->copySrc) x->copySrc->Release();
    delete x->copySrcZA;
    if (x->copySrcZ) x->copySrcZ->Release();
    if (x->vsQuad) x->vsQuad->Release();
    {
        std::map<u32, IDirect3DPixelShader9 *>::iterator it;
        for (it = x->copyShaders.begin(); it != x->copyShaders.end(); ++it)
            if (it->second) it->second->Release();
    }
    if (x->efbDepth) x->efbDepth->Release();
    if (x->backBuffer) x->backBuffer->Release();
    delete x;
}

void xb_gx_stats(XbGx *x, XbGxStats *out, int reset)
{
    *out = x->stats;
    if (reset)
    {
        u32 entries = x->stats.textureCacheEntries;
        memset(&x->stats, 0, sizeof(x->stats));
        x->stats.textureCacheEntries = entries;
    }
}

void xb_gx_shader_cache(XbGx *x, const char *path)
{
    xb_ss_open(x->store, path);
}

void xb_gx_shader_stats(XbGx *x, XbShaderStats *out, u32 *skipped)
{
    xb_ss_stats(x->store, out);
    *skipped = x->skipped;
    x->skipped = 0;
}
