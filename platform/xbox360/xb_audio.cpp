// HarissaCube - GameCube and Wii emulator for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#include "xb_audio.h"

#include <xtl.h>
#include <xaudio2.h>
#include <ppcintrinsics.h>
#include <math.h>
#include <string.h>

#include "../../core/common/cx_log.h"

#define SLOTS 64
#define SLOT_BYTES 16384
static int s_targetMs = XB_AUDIO_DEFAULT_MS;
#define TARGET_MS s_targetMs
#define START_MS (s_targetMs * 3 / 5)
#define RATE_GAIN 0.10f
#define RATE_MIN 0.90f
#define RATE_MAX 1.02f
#define RATE_SMOOTH 0.05f

static IXAudio2 *s_xa;
static IXAudio2MasteringVoice *s_master;
static IXAudio2SourceVoice *s_voice;
static CRITICAL_SECTION s_voiceLock;
static u32 s_rate;
static u8 s_slots[SLOTS][SLOT_BYTES];
static int s_next;
static DWORD s_lastSubmit;
static XbAudioStats s_stats;
static u64 s_framesSubmitted;
static int s_playing;
static float s_ratio, s_ratioApplied;
static u64 s_periodFrames;
static HANDLE s_athread, s_aevent;
static volatile int s_aquit;
int s_voiceLog;

#define RING_SLOTS 128
#define RING_BYTES 2048
struct AudioSlot { u32 len, rate; u8 data[RING_BYTES]; };
static AudioSlot s_ring[RING_SLOTS];
static volatile u32 s_ringWr, s_ringRd;
static int s_stretch;
#define STR_N 1024
#define STR_OV 256
#define STR_SEEK 160
#define STR_HS (STR_N - STR_OV)
#define STR_IN 16384
#define STR_MAX 2.5f
#define STR_HIGH 1.2f
#define STR_DRAIN 0.1f
#define STR_MIN 0.9f
static s16 s_in[STR_IN * 2];
static float s_inMono[STR_IN];
static u32 s_inLen;
static float s_inPos;
static s16 s_tail[STR_OV * 2];
static int s_haveTail;
static float s_tempo = 1.0f;
static s16 s_out[(STR_HS + 16) * 2 * 8];

void xb_audio_set_stretch(int on) { s_stretch = on; }

static u32 stretch_seek(u32 pos)
{
    u32 lo = pos > STR_SEEK ? pos - STR_SEEK : 0, hi = pos + STR_SEEK, best = pos, k, i;
    float bestScore = -1e30f;
    if (!s_haveTail) return pos;
    if (hi + STR_N > s_inLen) hi = s_inLen > STR_N ? s_inLen - STR_N : 0;
    float ty[STR_OV / 4];
    for (i = 0; i < STR_OV; i += 4) ty[i / 4] = (float)s_tail[2 * i] + (float)s_tail[2 * i + 1];
    for (k = lo; k <= hi; k += 2)
    {
        const float *a = s_inMono + k;
        float dot = 0, en = 1;
        for (i = 0; i < STR_OV; i += 4)
        {
            float x = a[i], y = ty[i / 4];
            dot += x * y;
            en += x * x;
        }
        dot /= sqrtf(en);
        if (dot > bestScore)
        {
            bestScore = dot;
            best = k;
        }
    }
    return best;
}

static u32 stretch_run(u32 maxSeg)
{
    u32 made = 0, seg = 0, i;
    while (seg < maxSeg && (u32)s_inPos + STR_SEEK + STR_N <= s_inLen)
    {
        u32 start = stretch_seek((u32)s_inPos);
        const s16 *a = s_in + 2 * start;
        s16 *o = s_out + 2 * made;
        if (s_haveTail)
            for (i = 0; i < STR_OV; i++)
            {
                float w = (float)i / (float)STR_OV;
                o[2 * i] = (s16)((float)s_tail[2 * i] * (1.0f - w) + (float)a[2 * i] * w);
                o[2 * i + 1] = (s16)((float)s_tail[2 * i + 1] * (1.0f - w) + (float)a[2 * i + 1] * w);
            }
        else
            memcpy(o, a, STR_OV * 4);
        memcpy(o + 2 * STR_OV, a + 2 * STR_OV, (STR_HS - STR_OV) * 4);
        memcpy(s_tail, a + 2 * STR_HS, STR_OV * 4);
        s_haveTail = 1;
        made += STR_HS;
        s_inPos += (float)STR_HS / s_tempo;
        seg++;
    }
    if ((u32)s_inPos > STR_SEEK + 64)
    {
        u32 drop = (u32)s_inPos - STR_SEEK - 64;
        memmove(s_in, s_in + 2 * drop, (s_inLen - drop) * 4);
        memmove(s_inMono, s_inMono + drop, (s_inLen - drop) * sizeof(float));
        s_inLen -= drop;
        s_inPos -= (float)drop;
    }
    return made;
}

static void submit_frames(const u8 *samples, u32 len);

int xb_audio_init(void)
{
    InitializeCriticalSection(&s_voiceLock);
    if (FAILED(XAudio2Create(&s_xa, 0, XAUDIO2_DEFAULT_PROCESSOR)))
    {
        CX_ERROR("[audio] XAudio2Create failed");
        s_xa = NULL;
        return -1;
    }
    if (FAILED(s_xa->CreateMasteringVoice(&s_master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, 0, NULL)))
    {
        CX_ERROR("[audio] CreateMasteringVoice failed");
        s_master = NULL;
        return -1;
    }
    return 0;
}

static void destroy_voice(void)
{
    if (s_voice)
    {
        if (s_voiceLog) CX_WARN("[audio] voice change: Stop");
        s_voice->Stop(0);
        if (s_voiceLog) CX_WARN("[audio] voice change: FlushSourceBuffers");
        s_voice->FlushSourceBuffers();
        if (s_voiceLog) CX_WARN("[audio] voice change: DestroyVoice");
        s_voice->DestroyVoice();
        if (s_voiceLog) CX_WARN("[audio] voice change: destroyed");
        s_voice = NULL;
    }
}

void xb_audio_shutdown(void)
{
    if (s_athread)
    {
        s_aquit = 1;
        if (s_aevent) SetEvent(s_aevent);
        WaitForSingleObject(s_athread, INFINITE);
        CloseHandle(s_athread);
        s_athread = NULL;
    }
    if (s_aevent)
    {
        CloseHandle(s_aevent);
        s_aevent = NULL;
    }
    if (s_xa)
    {
        EnterCriticalSection(&s_voiceLock);
        destroy_voice();
        LeaveCriticalSection(&s_voiceLock);
    }
    if (s_master) { s_master->DestroyVoice(); s_master = NULL; }
    if (s_xa) { s_xa->Release(); s_xa = NULL; }
}

static int create_voice_locked(u32 rate);

static int create_voice(u32 rate)
{
    int r;
    EnterCriticalSection(&s_voiceLock);
    r = create_voice_locked(rate);
    LeaveCriticalSection(&s_voiceLock);
    return r;
}

static int create_voice_locked(u32 rate)
{
    WAVEFORMATEX wf;
    destroy_voice();
    memset(&wf, 0, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = rate * 4;
    if (s_voiceLog) CX_WARN("[audio] voice change: CreateSourceVoice(%u Hz)", rate);
    if (FAILED(s_xa->CreateSourceVoice(&s_voice, &wf, 0, XAUDIO2_MAX_FREQ_RATIO, NULL, NULL, NULL)))
    {
        CX_ERROR("[audio] CreateSourceVoice(%u Hz) failed", rate);
        s_voice = NULL;
        return -1;
    }
    s_rate = rate;
    s_framesSubmitted = 0;
    s_playing = 0;
    s_ratio = s_ratioApplied = 1.0f;
    CX_INFO("[audio] voice at %u Hz", rate);
    return 0;
}

static u32 pending_frames(u32 *queued)
{
    XAUDIO2_VOICE_STATE vs;
    s_voice->GetState(&vs);
    *queued = vs.BuffersQueued;
    return vs.SamplesPlayed >= s_framesSubmitted ? 0 : (u32)(s_framesSubmitted - vs.SamplesPlayed);
}

static void sink_process(const u8 *samples, u32 len, u32 rate)
{
    if (!s_xa || !s_master || len == 0 || rate < 4000 || rate > 96000) return;
    if (!s_voice || rate != s_rate)
    {
        if (s_voiceLog) CX_WARN("[audio] rate %u -> %u (%u bytes)", s_rate, rate, len);
        if (create_voice(rate)) return;
        s_inLen = 0;
        s_inPos = 0;
        s_haveTail = 0;
        s_tempo = 1.0f;
    }
    if (s_stretch)
    {
        u32 frames = len / 4, queued, pending, made;
        float goal, fill, t;
        if (frames > STR_IN - s_inLen)
        {
            s_inLen = 0;
            s_inPos = 0;
            s_haveTail = 0;
        }
        if (frames > STR_IN) frames = STR_IN;
        memcpy(s_in + 2 * s_inLen, samples, frames * 4);
        {
            u32 f;
            for (f = 0; f < frames; f++) s_inMono[s_inLen + f] = (float)s_in[2 * (s_inLen + f)] + (float)s_in[2 * (s_inLen + f) + 1];
        }
        s_inLen += frames;
        pending = pending_frames(&queued);
        goal = (float)(s_rate * TARGET_MS / 1000) * 0.5f;
        fill = (float)pending / goal;
        if (fill < 1.0f) t = 1.0f + (STR_MAX - 1.0f) * (1.0f - fill);
        else if (fill <= STR_HIGH || !s_playing) t = 1.0f;
        else
        {
            t = 1.0f - STR_DRAIN * (fill - STR_HIGH);
            if (t < STR_MIN) t = STR_MIN;
        }
        s_tempo += (t - s_tempo) * 0.1f;
        s_stats.fillMs = (u32)((u64)pending * 1000 / s_rate);
        s_stats.ratioPermille = (u32)(s_tempo * 1000.0f + 0.5f);
        made = stretch_run(8);
        if (made) submit_frames((const u8 *)s_out, made * 4);
        return;
    }
    submit_frames(samples, len);
}

static void submit_frames(const u8 *samples, u32 len)
{
    XAUDIO2_BUFFER b;
    u32 queued, pending, frames;
    while (len > SLOT_BYTES)
    {
        submit_frames(samples, SLOT_BYTES);
        samples += SLOT_BYTES;
        len -= SLOT_BYTES;
    }
    pending = pending_frames(&queued);
    if (s_playing && queued == 0)
    {
        s_voice->Stop(0);
        s_playing = 0;
        s_stats.underruns++;
    }
    if (queued >= SLOTS - 1) { s_stats.dropped++; return; }
    if (len > SLOT_BYTES) len = SLOT_BYTES;
    len &= ~3u;
    frames = len / 4;
    memcpy(s_slots[s_next], samples, len);
    memset(&b, 0, sizeof(b));
    b.AudioBytes = len;
    b.pAudioData = s_slots[s_next];
    s_voice->SubmitSourceBuffer(&b, NULL);
    s_next = (s_next + 1) % SLOTS;
    s_framesSubmitted += frames;
    s_periodFrames += frames;
    s_stats.buffers++;
    s_lastSubmit = GetTickCount();

    if (!s_playing)
    {
        if (pending + frames >= s_rate * START_MS / 1000 || queued + 1 >= SLOTS - 1)
        {
            s_voice->Start(0, XAUDIO2_COMMIT_NOW);
            s_playing = 1;
        }
        return;
    }
    if (!s_stretch)
    {
        float fill = (float)pending / (float)(s_rate * TARGET_MS / 1000);
        float target = 1.0f + RATE_GAIN * (fill - 1.0f);
        if (target < RATE_MIN) target = RATE_MIN;
        if (target > RATE_MAX) target = RATE_MAX;
        s_ratio += (target - s_ratio) * RATE_SMOOTH;
        if (fabsf(s_ratio - s_ratioApplied) > 0.002f)
        {
            s_voice->SetFrequencyRatio(s_ratio, XAUDIO2_COMMIT_NOW);
            s_ratioApplied = s_ratio;
        }
        s_stats.ratioPermille = (u32)(s_ratio * 1000.0f + 0.5f);
        s_stats.fillMs = (u32)((u64)pending * 1000 / s_rate);
    }
}

int xb_audio_queued_ms(void)
{
    u32 queued, pending;
    if (!s_voice || GetTickCount() - s_lastSubmit > 250) return -1;
    EnterCriticalSection(&s_voiceLock);
    if (!s_voice)
    {
        LeaveCriticalSection(&s_voiceLock);
        return -1;
    }
    pending = pending_frames(&queued);
    LeaveCriticalSection(&s_voiceLock);
    {
        u32 rd = s_ringRd, count = (u32)(s_ringWr - rd), i;
        if (count > RING_SLOTS) count = RING_SLOTS;
        __lwsync();
        for (i = 0; i < count; i++)
        {
            AudioSlot *sl = &s_ring[(rd + i) % RING_SLOTS];
            pending += sl->len / 4;
        }
    }
    if (!s_playing && !pending) return 0;
    return (int)((u64)pending * 1000 / s_rate);
}

void xb_audio_stats(XbAudioStats *out, int reset)
{
    static u64 lastPlayed;
    static LARGE_INTEGER freq;
    static u64 lastTick;
    LARGE_INTEGER t;
    u64 now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    now = (u64)t.QuadPart * 1000 / (u64)freq.QuadPart;
    u64 played = 0;
    if (s_xa)
    {
        EnterCriticalSection(&s_voiceLock);
        if (s_voice)
        {
            XAUDIO2_VOICE_STATE vs;
            s_voice->GetState(&vs);
            played = vs.SamplesPlayed;
        }
        LeaveCriticalSection(&s_voiceLock);
    }
    s_stats.playedHz = (lastTick && now != lastTick && played >= lastPlayed) ? (u32)((played - lastPlayed) * 1000 / (now - lastTick)) : 0;
    s_stats.submittedHz = (lastTick && now != lastTick) ? (u32)(s_periodFrames * 1000 / (now - lastTick)) : 0;
    *out = s_stats;
    if (reset) { lastPlayed = played; lastTick = now; s_periodFrames = 0; }
    if (reset)
    {
        u32 ratio = s_stats.ratioPermille, fill = s_stats.fillMs;
        memset(&s_stats, 0, sizeof(s_stats));
        s_stats.ratioPermille = ratio;
        s_stats.fillMs = fill;
    }
}

void xb_audio_set_target_ms(int ms)
{
    s_targetMs = ms < 40 ? 40 : ms > 500 ? 500 : ms;
}

int xb_audio_target_ms(void) { return s_targetMs; }

static u32 s_ringDropped;

static DWORD WINAPI audio_thread(LPVOID p)
{
    DWORD lastLog = GetTickCount();
    u32 lastUnder = 0, lastDrop = 0, lastRingDrop = 0;
    (void)p;
    for (;;)
    {
        WaitForSingleObject(s_aevent, 20);
        if (s_aquit) break;
        if (GetTickCount() - lastLog >= 10000)
        {
            lastLog = GetTickCount();
            if (s_voice && s_playing)
                CX_INFO("[audio] queue %u ms, tempo %u/1000, ring %u, underruns +%u, dropped +%u/+%u", s_stats.fillMs,
                        s_stats.ratioPermille, (u32)(s_ringWr - s_ringRd), s_stats.underruns - lastUnder, s_stats.dropped - lastDrop,
                        s_ringDropped - lastRingDrop);
            lastUnder = s_stats.underruns;
            lastDrop = s_stats.dropped;
            lastRingDrop = s_ringDropped;
        }
        while (s_ringRd != s_ringWr)
        {
            AudioSlot *sl = &s_ring[s_ringRd % RING_SLOTS];
            __lwsync();
            sink_process(sl->data, sl->len, sl->rate);
            __lwsync();
            s_ringRd = s_ringRd + 1;
        }
    }
    return 0;
}

void xb_audio_start_thread(int hw)
{
    if (s_athread || !s_xa) return;
    s_aevent = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!s_aevent)
    {
        CX_ERROR("[audio] worker event creation failed; using direct audio submission");
        return;
    }
    s_aquit = 0;
    s_ringRd = s_ringWr;
    s_athread = CreateThread(NULL, 64 * 1024, audio_thread, NULL, CREATE_SUSPENDED, NULL);
    if (!s_athread)
    {
        CloseHandle(s_aevent);
        s_aevent = NULL;
        CX_ERROR("[audio] worker thread creation failed; using direct audio submission");
        return;
    }
    XSetThreadProcessor(s_athread, hw);
    SetThreadPriority(s_athread, THREAD_PRIORITY_ABOVE_NORMAL);
    ResumeThread(s_athread);
    CX_INFO("[audio] stretching and submits on hardware thread %d", hw);
}

void xb_audio_sink(void *user, const u8 *samples, u32 len, u32 rate)
{
    (void)user;
    if (!s_athread)
    {
        sink_process(samples, len, rate);
        return;
    }
    while (len)
    {
        u32 n = len > RING_BYTES ? RING_BYTES : len;
        AudioSlot *sl;
        if (s_ringWr - s_ringRd >= RING_SLOTS)
        {
            s_ringDropped++;
            return;
        }
        sl = &s_ring[s_ringWr % RING_SLOTS];
        memcpy(sl->data, samples, n);
        sl->len = n;
        sl->rate = rate;
        __lwsync();
        s_ringWr = s_ringWr + 1;
        samples += n;
        len -= n;
    }
    SetEvent(s_aevent);
}
