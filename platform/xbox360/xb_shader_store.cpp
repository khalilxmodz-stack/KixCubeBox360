// HarissaCube - GameCube and Wii emulator for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#include "xb_shader_store.h"

#include <xtl.h>
#include <d3dx9.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "../../core/common/cx_log.h"

static const char s_magic[8] = { 'C', 'X', 'S', 'H', 'A', 'D', 'R', '1' };

struct Job
{
    u64 key;
    int vs;
    std::string src;
};

struct Entry
{
    int state;
    std::vector<u8> code;
};

struct XbShaderStore
{
    CRITICAL_SECTION lock;
    HANDLE thread, thread2, wake;
    volatile LONG quit;
    int async;
    std::map<u64, Entry> entries;
    std::deque<Job> jobs;
    FILE *file;
    XbShaderStats stats;
};

u64 xb_ss_key(const char *src, int vs)
{
    u64 h = 0xCBF29CE484222325ull ^ (u64)(vs ? 0x5653 : 0x5053);
    for (; *src; src++)
    {
        h ^= (u8)*src;
        h *= 0x100000001B3ull;
    }
    return h;
}

static void compile(XbShaderStore *ss, const Job *j)
{
    LPD3DXBUFFER code = NULL, err = NULL;
    u64 t0 = __mftb();
    HRESULT hr = D3DXCompileShader(j->src.c_str(), (UINT)j->src.size(), NULL, NULL, "main", j->vs ? "vs_3_0" : "ps_3_0",
                                   g_xbShaderFlags, &code, &err, NULL);
    u64 dt = __mftb() - t0;
    EnterCriticalSection(&ss->lock);
    {
        Entry *e = &ss->entries[j->key];
        ss->stats.tCompile += dt;
        if (FAILED(hr) || !code)
        {
            e->state = -1;
            ss->stats.failed++;
        }
        else
        {
            u32 n = code->GetBufferSize();
            e->code.resize(n);
            memcpy(&e->code[0], code->GetBufferPointer(), n);
            e->state = 1;
            ss->stats.compiled++;
            if (ss->file)
            {
                fwrite(&j->key, 8, 1, ss->file);
                fwrite(&n, 4, 1, ss->file);
                fwrite(&e->code[0], 1, n, ss->file);
                /* Shader bytecode is a rebuildable cache. Flush in batches to avoid
                   stalling the renderer on a synchronous file flush for every shader. */
                if ((ss->stats.compiled & 15u) == 0) fflush(ss->file);
            }
        }
    }
    LeaveCriticalSection(&ss->lock);
    if (FAILED(hr))
    {
        char msg[200];
        _snprintf(msg, sizeof(msg), "%s", err ? (const char *)err->GetBufferPointer() : "no message");
        msg[sizeof(msg) - 1] = 0;
        CX_ERROR("[shader] %s %016llX failed (hr %08X): %s", j->vs ? "vertex" : "pixel", (unsigned long long)j->key, (u32)hr, msg);
    }
    if (code) code->Release();
    if (err) err->Release();
}

static DWORD WINAPI worker(LPVOID arg)
{
    XbShaderStore *ss = (XbShaderStore *)arg;
    while (!ss->quit)
    {
        Job j;
        int have = 0;
        EnterCriticalSection(&ss->lock);
        if (!ss->jobs.empty())
        {
            j = ss->jobs.front();
            ss->jobs.pop_front();
            have = 1;
        }
        LeaveCriticalSection(&ss->lock);
        if (have) compile(ss, &j);
        else WaitForSingleObject(ss->wake, 100);
    }
    return 0;
}

int g_xbShaderThread = 3;
int g_xbShaderThread2 = 1;
u32 g_xbShaderFlags;

XbShaderStore *xb_ss_create(int async)
{
    XbShaderStore *ss = new XbShaderStore;
    InitializeCriticalSection(&ss->lock);
    ss->quit = 0;
    ss->file = NULL;
    ss->async = async;
    ss->thread = ss->thread2 = NULL;
    ss->wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    memset(&ss->stats, 0, sizeof(ss->stats));
    if (async)
    {
        ss->thread = CreateThread(NULL, 256 * 1024, worker, ss, CREATE_SUSPENDED, NULL);
        if (ss->thread)
        {
            XSetThreadProcessor(ss->thread, g_xbShaderThread);
            ResumeThread(ss->thread);
        }
        else
            ss->async = 0;
        if (ss->async && g_xbShaderThread2 >= 0 && g_xbShaderThread2 <= 5)
        {
            ss->thread2 = CreateThread(NULL, 256 * 1024, worker, ss, CREATE_SUSPENDED, NULL);
            if (ss->thread2)
            {
                XSetThreadProcessor(ss->thread2, g_xbShaderThread2);
                ResumeThread(ss->thread2);
            }
        }
    }
    return ss;
}

void xb_ss_free(XbShaderStore *ss)
{
    if (!ss) return;
    if (ss->thread)
    {
        InterlockedExchange(&ss->quit, 1);
        SetEvent(ss->wake);
        if (ss->thread2) SetEvent(ss->wake);
        WaitForSingleObject(ss->thread, INFINITE);
        CloseHandle(ss->thread);
        if (ss->thread2)
        {
            SetEvent(ss->wake);
            WaitForSingleObject(ss->thread2, INFINITE);
            CloseHandle(ss->thread2);
        }
    }
    if (ss->file) fclose(ss->file);
    CloseHandle(ss->wake);
    DeleteCriticalSection(&ss->lock);
    delete ss;
}

void xb_ss_open(XbShaderStore *ss, const char *path)
{
    FILE *f;
    char magic[8];
    u32 n = 0;
    long good = 8;
    if (!path) return;
    EnterCriticalSection(&ss->lock);
    if (ss->file) fclose(ss->file);
    ss->file = NULL;
    f = fopen(path, "rb");
    if (f)
    {
        if (fread(magic, 1, 8, f) == 8 && !memcmp(magic, s_magic, 8))
            for (;;)
            {
                u64 key;
                u32 size;
                if (fread(&key, 8, 1, f) != 1 || fread(&size, 4, 1, f) != 1 || size > (1u << 20)) break;
                {
                    Entry *e = &ss->entries[key];
                    e->code.resize(size);
                    if (!size || fread(&e->code[0], 1, size, f) != size)
                    {
                        ss->entries.erase(key);
                        break;
                    }
                    e->state = 1;
                    n++;
                    good = ftell(f);
                }
            }
        fclose(f);
    }
    ss->stats.loaded += n;
    f = fopen(path, n ? "r+b" : "w+b");
    if (f && !n) fwrite(s_magic, 1, 8, f);
    if (f && n) fseek(f, good, SEEK_SET);
    ss->file = f;
    LeaveCriticalSection(&ss->lock);
    CX_INFO("[shader] %u compiled shaders loaded from %s%s", n, path, f ? "" : " (cannot write it)");
}

int xb_ss_get(XbShaderStore *ss, u64 key, int vs, const char *src, const void **code, u32 *size)
{
    int state;
    EnterCriticalSection(&ss->lock);
    {
        std::map<u64, Entry>::iterator it = ss->entries.find(key);
        if (it == ss->entries.end())
        {
            if (!src)
            {
                LeaveCriticalSection(&ss->lock);
                return -1;
            }
            {
                Job j;
                Entry *e = &ss->entries[key];
                e->state = 0;
                j.key = key;
                j.vs = vs;
                j.src = src;
                if (ss->async)
                {
                    ss->jobs.push_back(j);
                    LeaveCriticalSection(&ss->lock);
                    SetEvent(ss->wake);
                    return 0;
                }
                LeaveCriticalSection(&ss->lock);
                compile(ss, &j);
                EnterCriticalSection(&ss->lock);
                it = ss->entries.find(key);
            }
        }
        state = it->second.state;
        if (state == 1)
        {
            *code = &it->second.code[0];
            *size = (u32)it->second.code.size();
        }
    }
    LeaveCriticalSection(&ss->lock);
    return state;
}

void xb_ss_stats(XbShaderStore *ss, XbShaderStats *out)
{
    EnterCriticalSection(&ss->lock);
    *out = ss->stats;
    out->pending = (u32)ss->jobs.size();
    LeaveCriticalSection(&ss->lock);
}
