// OpenAL and AudioConverter for the game's sound system, on top of macOS's OpenAL.framework and AudioToolbox.
//
// Black Ops (Aspyr) mixes through OpenAL directly: one device and context, sources and queued buffers per voice.
// Sound data the engine cannot hand over as PCM goes through an AudioConverter with a guest input callback first,
// and buffers are filled with alBufferData or Apple's alBufferDataStatic extension (looked up through
// alcGetProcAddress). Guest memory is plain host memory (G2H), so data pointers and ALuint / ALint / float arrays
// pass straight through; only device, context and converter handles (64-bit host pointers) need mapping to
// 32-bit guest handles.
#define AL_SILENCE_DEPRECATION
#include <time.h>
#include "rt.h"
#include "tables.h"
#include "game32.h"
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#include <AudioToolbox/AudioToolbox.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RET
#define RET(v) (c->eax = (uint32_t)(v))
#endif
#define GPTR(a) ((a) ? (void *)G2H(a) : NULL)

static pthread_mutex_t al_mu = PTHREAD_MUTEX_INITIALIZER;

// the first OpenAL errors are logged
static void al_check(const char *what) {
    ALenum e = alGetError();
    static int budget = 20;
    if (e && budget > 0) { budget--; fprintf(stderr, "[al] error 0x%x after %s\n", e, what); }
}

// ---- handle tables (guest handle = base + index + 1; 0 stays NULL) ----
#define NDEV 8
#define NCTX 8
#define DEV_BASE 0xA1D00u
#define CTX_BASE 0xA1C00u
static ALCdevice *devs[NDEV];
static ALCcontext *ctxs[NCTX];
static uint32_t dev_handle(ALCdevice *d) {
    if (!d) return 0;
    pthread_mutex_lock(&al_mu);
    uint32_t h = 0;
    for (int i = 0; i < NDEV && !h; i++) if (devs[i] == d) h = DEV_BASE + i + 1;
    for (int i = 0; i < NDEV && !h; i++) if (!devs[i]) { devs[i] = d; h = DEV_BASE + i + 1; }
    pthread_mutex_unlock(&al_mu);
    if (!h) fprintf(stderr, "[al] too many OpenAL devices\n");
    return h;
}
static ALCdevice *dev_of(uint32_t h) { return h > DEV_BASE && h <= DEV_BASE + NDEV ? devs[h - DEV_BASE - 1] : NULL; }
static uint32_t ctx_handle(ALCcontext *x) {
    if (!x) return 0;
    pthread_mutex_lock(&al_mu);
    uint32_t h = 0;
    for (int i = 0; i < NCTX && !h; i++) if (ctxs[i] == x) h = CTX_BASE + i + 1;
    for (int i = 0; i < NCTX && !h; i++) if (!ctxs[i]) { ctxs[i] = x; h = CTX_BASE + i + 1; }
    pthread_mutex_unlock(&al_mu);
    if (!h) fprintf(stderr, "[al] too many OpenAL contexts\n");
    return h;
}
static ALCcontext *ctx_of(uint32_t h) { return h > CTX_BASE && h <= CTX_BASE + NCTX ? ctxs[h - CTX_BASE - 1] : NULL; }

// ---- ALC ----
void I__alcOpenDevice(CPU *c) {
    const char *name = GPTR(ARG(0));
    ALCdevice *d = alcOpenDevice(name);
    if (!d) fprintf(stderr, "[al] alcOpenDevice(%s) failed\n", name ? name : "default");
    RET(dev_handle(d));
}
void I__alcCloseDevice(CPU *c) {
    uint32_t h = ARG(0); ALCdevice *d = dev_of(h);
    ALCboolean r = d ? alcCloseDevice(d) : ALC_FALSE;
    if (r) { pthread_mutex_lock(&al_mu); devs[h - DEV_BASE - 1] = NULL; pthread_mutex_unlock(&al_mu); }
    RET(r);
}
void I__alcCreateContext(CPU *c) {
    ALCcontext *x = alcCreateContext(dev_of(ARG(0)), (const ALCint *)GPTR(ARG(1)));
    if (!x) fprintf(stderr, "[al] alcCreateContext failed\n");
    RET(ctx_handle(x));
}
void I__alcDestroyContext(CPU *c) {
    uint32_t h = ARG(0); ALCcontext *x = ctx_of(h);
    if (x) { alcDestroyContext(x); pthread_mutex_lock(&al_mu); ctxs[h - CTX_BASE - 1] = NULL; pthread_mutex_unlock(&al_mu); }
}
void I__alcMakeContextCurrent(CPU *c) { RET(alcMakeContextCurrent(ctx_of(ARG(0)))); }
void I__alcProcessContext(CPU *c) { ALCcontext *x = ctx_of(ARG(0)); if (x) alcProcessContext(x); }
void I__alcSuspendContext(CPU *c) { ALCcontext *x = ctx_of(ARG(0)); if (x) alcSuspendContext(x); }

// alcGetString: copy the host string (device lists are double-NUL terminated) into guest memory once per pointer.
#define NSTR 32
static struct { const char *host; uint32_t guest; } strs[NSTR];
static int nstrs;
void I__alcGetString(CPU *c) {
    uint32_t dh = ARG(0); ALCenum p = (ALCenum)ARG(1);
    const char *s = alcGetString(dev_of(dh), p);
    if (!s) { RET(0); return; }
    pthread_mutex_lock(&al_mu);
    uint32_t g = 0;
    for (int i = 0; i < nstrs && !g; i++) if (strs[i].host == s) g = strs[i].guest;
    if (!g) {
        size_t n = strlen(s) + 1;
        if (!dh && (p == ALC_DEVICE_SPECIFIER || p == ALC_CAPTURE_DEVICE_SPECIFIER || p == 0x1013 /* ALL_DEVICES */))
            while (s[n]) n += strlen(s + n) + 1;   // list: strings up to the empty one
        g = gmalloc((uint32_t)n + 1);
        memcpy(G2H(g), s, n); ((char *)G2H(g))[n] = 0;
        if (nstrs < NSTR) { strs[nstrs].host = s; strs[nstrs].guest = g; nstrs++; }
    }
    pthread_mutex_unlock(&al_mu);
    RET(g);
}

// Apple extension, looked up by the game: void alBufferDataStatic(ALint buffer, ALenum format, const ALvoid *data,
// ALsizei size, ALsizei freq). The data stays in guest memory, owned by the game as on the original.
typedef void (*buffer_static_fn)(ALint, ALenum, const ALvoid *, ALsizei, ALsizei);
static buffer_static_fn host_buffer_static;
static void G_alBufferDataStatic(CPU *c) {
    host_buffer_static((ALint)ARG(0), (ALenum)ARG(1), GPTR(ARG(2)), (ALsizei)ARG(3), (ALsizei)ARG(4));
    al_check("alBufferDataStatic");
}
void I__alcGetProcAddress(CPU *c) {
    const char *name = GPTR(ARG(1));
    uint32_t r = 0;
    if (name && !strcmp(name, "alBufferDataStatic")) {
        if (!host_buffer_static) host_buffer_static = (buffer_static_fn)alcGetProcAddress(NULL, "alBufferDataStatic");
        if (host_buffer_static) r = rt_host_fn(G_alBufferDataStatic);
    }
    RET(r);
}


// ---- AL: global state ----
void I__alDistanceModel(CPU *c) { alDistanceModel((ALenum)ARG(0)); }
void I__alDopplerFactor(CPU *c) { alDopplerFactor(ARGF(0)); }
void I__alDopplerVelocity(CPU *c) { alDopplerVelocity(ARGF(0)); }
void I__alListenerf(CPU *c) { alListenerf((ALenum)ARG(0), ARGF(1)); }
void I__alListener3f(CPU *c) { alListener3f((ALenum)ARG(0), ARGF(1), ARGF(2), ARGF(3)); }
void I__alListenerfv(CPU *c) { alListenerfv((ALenum)ARG(0), (const ALfloat *)GPTR(ARG(1))); }

// live source / buffer counts, named in the failure messages: macOS OpenAL has a fixed source limit, and a leak there
// silences new sounds
static volatile int32_t live_src, live_buf;
static void live_note(volatile int32_t *v, int d) { __atomic_add_fetch(v, d, __ATOMIC_RELAXED); }
// ---- AL: buffers ----
void I__alGenBuffers(CPU *c) {
    alGenBuffers((ALsizei)ARG(0), (ALuint *)GPTR(ARG(1)));
    ALenum e = alGetError(); if (e) { static int k; if (k++ < 20) fprintf(stderr, "[al] alGenBuffers failed: 0x%x with %d buffers alive\n", e, (int)live_buf); }
    else live_note(&live_buf, (int)ARG(0));
}
void I__alDeleteBuffers(CPU *c) {
    alDeleteBuffers((ALsizei)ARG(0), (const ALuint *)GPTR(ARG(1)));
    ALenum e = alGetError(); if (e) { static int k; if (k++ < 20) fprintf(stderr, "[al] alDeleteBuffers failed: 0x%x\n", e); }
    else live_note(&live_buf, -(int)ARG(0));
}
void I__alBufferData(CPU *c) {
    alBufferData((ALuint)ARG(0), (ALenum)ARG(1), GPTR(ARG(2)), (ALsizei)ARG(3), (ALsizei)ARG(4));
    al_check("alBufferData");
}

// ---- AL: sources ----
void I__alGenSources(CPU *c) {
    ALsizei n = (ALsizei)ARG(0);
    alGenSources(n, (ALuint *)GPTR(ARG(1)));
    ALenum e = alGetError();
    if (e) { static int k; if (k++ < 20) fprintf(stderr, "[al] alGenSources(%d) failed: 0x%x with %d sources alive\n", (int)n, e, (int)live_src); if (ARG(1)) for (ALsizei i = 0; i < n; i++) wr32(ARG(1) + 4 * (uint32_t)i, 0); }
    else live_note(&live_src, n);
}
void I__alDeleteSources(CPU *c) {
    alDeleteSources((ALsizei)ARG(0), (const ALuint *)GPTR(ARG(1)));
    if (!alGetError()) live_note(&live_src, -(int)ARG(0));
    else al_check("alDeleteSources");
}
void I__alSourcef(CPU *c) { alSourcef((ALuint)ARG(0), (ALenum)ARG(1), ARGF(2)); }
void I__alSource3f(CPU *c) { alSource3f((ALuint)ARG(0), (ALenum)ARG(1), ARGF(2), ARGF(3), ARGF(4)); }
void I__alSourcei(CPU *c) {
    ALenum p = (ALenum)ARG(1);
    alSourcei((ALuint)ARG(0), p, (ALint)ARG(2));
}
void I__alGetSourcef(CPU *c) {
    alGetSourcef((ALuint)ARG(0), (ALenum)ARG(1), (ALfloat *)GPTR(ARG(2)));
}
// AL_BUFFER of a source that has played all its buffers reads 0, as on the Mac OS X 10.6/10.7 OpenAL the game was
// written for (it moved played buffers off the active queue). Aspyr's XAudio2 GetState (0xa9704) reports a static
// voice as finished only when AL_BUFFER is 0; today's OpenAL keeps returning the buffer, so finished voices never
// came free, the engine's 64-voice pool filled up and sounds dropped out (first distant ones, then all).
void I__alGetSourcei(CPU *c) {
    alGetSourcei((ALuint)ARG(0), (ALenum)ARG(1), (ALint *)GPTR(ARG(2)));
    if (ARG(1) == AL_BUFFER && ARG(2) && rd32(ARG(2))) {
        ALint st = 0, q = 0, p = 0; ALuint s = (ALuint)ARG(0);
        alGetSourcei(s, AL_SOURCE_STATE, &st);
        if (st == AL_STOPPED) {
            alGetSourcei(s, AL_BUFFERS_QUEUED, &q); alGetSourcei(s, AL_BUFFERS_PROCESSED, &p);
            if (q > 0 && p >= q) wr32(ARG(2), 0);
        }
    }
}
void I__alSourcePlay(CPU *c) { alSourcePlay((ALuint)ARG(0)); al_check("alSourcePlay"); }
void I__alSourcePause(CPU *c) { alSourcePause((ALuint)ARG(0)); }
void I__alSourceQueueBuffers(CPU *c) {
    alSourceQueueBuffers((ALuint)ARG(0), (ALsizei)ARG(1), (const ALuint *)GPTR(ARG(2)));
    al_check("alSourceQueueBuffers");
}
void I__alSourceUnqueueBuffers(CPU *c) {
    alSourceUnqueueBuffers((ALuint)ARG(0), (ALsizei)ARG(1), (ALuint *)GPTR(ARG(2)));
}

// ---- AudioConverter ----
// The game uses the old AudioConverterFillBuffer with a byte-based input callback
//   OSStatus proc(AudioConverterRef, UInt32 *ioDataSize, void **outData, void *userData)
// (sub_a9609: hands out whole packets of a constant-bitrate source). That call is long deprecated, so it runs here
// through AudioConverterFillComplexBuffer, asking the guest callback for packets * mBytesPerPacket bytes.
// AudioStreamBasicDescription has the same 40-byte layout on i386 and arm64.
#define NCONV 64
#define CONV_BASE 0xAC000u
typedef struct {
    AudioConverterRef ref;
    AudioStreamBasicDescription in, out;
    uint32_t tmp;            // guest scratch: UInt32 size + void *ptr for the callback's out-parameters
    CPU *c; uint32_t proc, user, handle;
} Conv;
static Conv convs[NCONV];
static Conv *conv_of(uint32_t h) { return h > CONV_BASE && h <= CONV_BASE + NCONV && convs[h - CONV_BASE - 1].ref ? &convs[h - CONV_BASE - 1] : NULL; }
static void fourcc(uint32_t id, char *s) { for (int i = 0; i < 4; i++) { char ch = (char)(id >> (24 - 8 * i)); s[i] = ch >= 32 && ch < 127 ? ch : '?'; } s[4] = 0; }

void I__AudioConverterNew(CPU *c) {
    AudioStreamBasicDescription in, out;
    memcpy(&in, G2H(ARG(0)), sizeof in); memcpy(&out, G2H(ARG(1)), sizeof out);
    uint32_t outref = ARG(2);
    AudioConverterRef ref = NULL;
    OSStatus st = AudioConverterNew(&in, &out, &ref);
    uint32_t h = 0;
    if (!st) {
        pthread_mutex_lock(&al_mu);
        for (int i = 0; i < NCONV && !h; i++) if (!convs[i].ref) {
            convs[i] = (Conv){ .ref = ref, .in = in, .out = out, .handle = CONV_BASE + i + 1 };
            h = convs[i].handle;
        }
        pthread_mutex_unlock(&al_mu);
        if (!h) { AudioConverterDispose(ref); st = -50; fprintf(stderr, "[al] too many AudioConverters\n"); }
        else if (!convs[h - CONV_BASE - 1].tmp) convs[h - CONV_BASE - 1].tmp = gmalloc(8);
    }
    if (st) {   // failures only
        char a[5], b[5]; fourcc(in.mFormatID, a); fourcc(out.mFormatID, b);
        fprintf(stderr, "[al] AudioConverterNew '%s' %.0f Hz %u ch %u B/packet -> '%s' %u ch %u bit: %d\n", a, in.mSampleRate,
                (unsigned)in.mChannelsPerFrame, (unsigned)in.mBytesPerPacket, b, (unsigned)out.mChannelsPerFrame, (unsigned)out.mBitsPerChannel, (int)st);
    }
    if (outref) wr32(outref, h);
    RET(st);
}
void I__AudioConverterDispose(CPU *c) {
    Conv *v = conv_of(ARG(0));
    if (!v) { RET(0); return; }
    AudioConverterDispose(v->ref);
    pthread_mutex_lock(&al_mu); v->ref = NULL; pthread_mutex_unlock(&al_mu);   // keeps tmp for the next converter in this slot
    RET(0);
}
static OSStatus conv_input(AudioConverterRef ref, UInt32 *packets, AudioBufferList *io, AudioStreamPacketDescription **desc, void *ud) {
    (void)ref;
    Conv *v = ud;
    uint32_t bpp = v->in.mBytesPerPacket;
    if (!bpp) {   // variable bitrate input would need packet descriptions, which the old callback cannot give
        static int once; if (!once++) fprintf(stderr, "[al] AudioConverter: variable-bitrate input is not supported\n");
        *packets = 0; io->mBuffers[0].mData = NULL; io->mBuffers[0].mDataByteSize = 0; return 0;
    }
    wr32(v->tmp, *packets * bpp); wr32(v->tmp + 4, 0);
    uint32_t a[4] = { v->handle, v->tmp, v->tmp + 4, v->user };
    OSStatus st = (OSStatus)guest_call(v->c, v->proc, 4, a);
    uint32_t got = rd32(v->tmp), p = rd32(v->tmp + 4);
    io->mNumberBuffers = 1;
    io->mBuffers[0].mNumberChannels = v->in.mChannelsPerFrame;
    io->mBuffers[0].mData = got && p ? G2H(p) : NULL;
    io->mBuffers[0].mDataByteSize = got && p ? got : 0;
    *packets = got && p ? got / bpp : 0;
    if (desc) *desc = NULL;
    return st;
}
// OSStatus AudioConverterFillBuffer(AudioConverterRef, AudioConverterInputDataProc, void *userData,
//                                   UInt32 *ioOutputDataSize, void *outOutputData)
void I__AudioConverterFillBuffer(CPU *c) {
    Conv *v = conv_of(ARG(0));
    uint32_t iosize = ARG(3), outp = ARG(4);
    if (!v || !iosize) { RET(-50); return; }
    v->c = c; v->proc = ARG(1); v->user = ARG(2);
    uint32_t size = rd32(iosize), bpp = v->out.mBytesPerPacket ? v->out.mBytesPerPacket : 1;
    UInt32 packets = size / bpp;
    AudioBufferList abl;
    abl.mNumberBuffers = 1;
    abl.mBuffers[0].mNumberChannels = v->out.mChannelsPerFrame;
    abl.mBuffers[0].mDataByteSize = packets * bpp;
    abl.mBuffers[0].mData = GPTR(outp);
    OSStatus st = AudioConverterFillComplexBuffer(v->ref, conv_input, v, &packets, &abl, NULL);
    wr32(iosize, st && !packets ? 0 : abl.mBuffers[0].mDataByteSize);
    RET(st);
}
