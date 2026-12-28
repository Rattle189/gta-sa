/* A stand-in for the BASS sound library, which CLEO links against for the
 * script commands that play audio files. Written from the library's public
 * documentation. Files are decoded as they play (MP3 through the system's
 * libmpg123 if it is there, Ogg Vorbis through libvorbisfile, WAV through
 * SDL) and mixed to an SDL audio stream of their own, with BASS's 3D model:
 * distance roll-off between a minimum and maximum distance, and panning by
 * where the sound is relative to the listener. No Doppler, no effects. */
#include "loader.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <dlfcn.h>
#include <pthread.h>
#include <SDL3/SDL.h>
#include <vorbis/vorbisfile.h>

#define SFN(name) static uint64_t name(uint32_t *a)
static int last_error;
enum { BASS_OK = 0, BASS_ERROR_FILEOPEN = 2, BASS_ERROR_HANDLE = 5, BASS_ERROR_ILLPARAM = 20, BASS_ERROR_FILEFORM = 41 };
enum { F_LOOP = 4, F_3D = 8, F_MUTEMAX = 0x20000 };
enum { ACTIVE_STOPPED = 0, ACTIVE_PLAYING = 1, ACTIVE_PAUSED = 3 };
enum { OUT_RATE = 44100, BLK = 2048, CHANS = 64 };

SDL_AudioDeviceID loader_audio_device(void);                /* dsound.c: the output the user chose */

/* libmpg123, looked up at run time so that the program starts without it */
static struct {
    int tried, ok;
    void *(*new_)(const char *, int *); void (*delete_)(void *);
    int (*open)(void *, const char *); int (*close)(void *);
    int (*getformat)(void *, long *, int *, int *); int (*format_none)(void *); int (*format)(void *, long, int, int);
    int (*read)(void *, void *, size_t, size_t *); long (*seek)(void *, long, int); long (*length)(void *);
} mp;
static int mp_load(void)
{
    if (mp.tried) return mp.ok;
    mp.tried = 1;
    void *h = dlopen("libmpg123.so.0", RTLD_NOW);
    if (!h) { LOG("script audio: libmpg123.so.0 is not installed, so MP3 files stay silent (the package is usually called mpg123)"); return 0; }
    int (*init)(void) = dlsym(h, "mpg123_init"); if (init) init();
    mp.new_ = dlsym(h, "mpg123_new"); mp.delete_ = dlsym(h, "mpg123_delete"); mp.open = dlsym(h, "mpg123_open"); mp.close = dlsym(h, "mpg123_close");
    mp.getformat = dlsym(h, "mpg123_getformat"); mp.format_none = dlsym(h, "mpg123_format_none"); mp.format = dlsym(h, "mpg123_format");
    mp.read = dlsym(h, "mpg123_read"); mp.seek = dlsym(h, "mpg123_seek"); mp.length = dlsym(h, "mpg123_length");
    mp.ok = mp.new_ && mp.delete_ && mp.open && mp.close && mp.getformat && mp.format_none && mp.format && mp.read && mp.seek && mp.length;
    return mp.ok;
}

struct chan {
    int used, state, ended; uint32_t handle, flags;
    void *mh; OggVorbis_File vf; int is_ogg; int16_t *mem;   /* one of three sources */
    long rate; int ch; uint64_t total;                       /* frames in the file */
    int16_t blk[BLK * 2]; int blk_n; uint64_t blk_at;        /* the decoded block and the frame it starts at */
    double pos;                                              /* play position, in frames */
    float vol, pan, freq, p[3], mind, maxd;
};
static struct chan chans[CHANS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static SDL_AudioStream *out_stream;
static struct { float p[3], front[3], top[3], rolloff, distf; } ear = { {0,0,0}, {0,0,1}, {0,1,0}, 1.0f, 1.0f };
static uint32_t next_gen = 1;

static struct chan *find(uint32_t h)
{
    unsigned i = h & 0xff;
    if ((h >> 28) != 0xb || i >= CHANS || !chans[i].used || chans[i].handle != h) { last_error = BASS_ERROR_HANDLE; return NULL; }
    last_error = BASS_OK;
    return &chans[i];
}
static void src_seek(struct chan *c, uint64_t frame)
{
    if (c->mh) mp.seek(c->mh, (long)frame, SEEK_SET);
    else if (c->is_ogg) ov_pcm_seek(&c->vf, (ogg_int64_t)frame);
    c->blk_at = frame; c->blk_n = 0;
}
static int src_read(struct chan *c)                         /* the next block; 0 at the end of the file */
{
    c->blk_at += c->blk_n; c->blk_n = 0;
    if (c->mem) {
        if (c->blk_at >= c->total) return 0;
        uint64_t n = c->total - c->blk_at; if (n > BLK) n = BLK;
        memcpy(c->blk, c->mem + c->blk_at * c->ch, n * c->ch * 2);
        c->blk_n = (int)n;
    } else {
        size_t want = (size_t)BLK * c->ch * 2, got = 0;
        while (got < want) {
            if (c->mh) { size_t done = 0; int r = mp.read(c->mh, (char *)c->blk + got, want - got, &done); got += done; if (r != 0 || !done) break; }
            else { int sec; long r = ov_read(&c->vf, (char *)c->blk + got, (int)(want - got), 0, 2, 1, &sec); if (r <= 0) break; got += r; }
        }
        c->blk_n = (int)(got / (c->ch * 2));
    }
    return c->blk_n;
}
static void src_close(struct chan *c)
{
    if (c->mh) { mp.close(c->mh); mp.delete_(c->mh); }
    if (c->is_ogg) ov_clear(&c->vf);
    if (c->mem) SDL_free(c->mem);
    c->mh = NULL; c->is_ogg = 0; c->mem = NULL;
}

static void gains(const struct chan *c, float *gl, float *gr)
{
    float g = c->vol, pan = c->pan;
    if (c->flags & F_3D) {
        float rel[3], d = 0;
        for (int i = 0; i < 3; i++) { rel[i] = c->p[i] - ear.p[i]; d += rel[i] * rel[i]; }
        d = sqrtf(d);
        float mind = c->mind > 0.01f ? c->mind : 0.01f, dc = d;
        if (dc > c->maxd && c->maxd > mind) { dc = c->maxd; if (c->flags & F_MUTEMAX) g = 0; }
        if (dc > mind) g *= mind / (mind + ear.rolloff * (dc - mind));
        const float *t = ear.top, *f = ear.front;            /* left-handed: right = top x front */
        float right[3] = { t[1]*f[2] - t[2]*f[1], t[2]*f[0] - t[0]*f[2], t[0]*f[1] - t[1]*f[0] };
        pan = d > 0.001f ? (rel[0]*right[0] + rel[1]*right[1] + rel[2]*right[2]) / d : 0;
        pan *= 0.8f;                                         /* a sound to one side is still heard a little in the far ear */
    }
    if (pan > 1) pan = 1;
    if (pan < -1) pan = -1;
    float ang = (pan + 1) * 0.25f * (float)M_PI;
    *gl = g * cosf(ang) * 1.41421f; *gr = g * sinf(ang) * 1.41421f;
    if (!(c->flags & F_3D) && pan == 0) *gl = *gr = g;
}
static void SDLCALL mixer(void *ud, SDL_AudioStream *s, int additional, int total)
{
    (void)ud; (void)total;
    static float acc[1024 * 2]; int16_t out[1024 * 2];
    while (additional > 0) {
        int frames = additional / 4; if (frames > 1024) frames = 1024; if (frames < 1) frames = 1;
        memset(acc, 0, sizeof(float) * 2 * frames);
        pthread_mutex_lock(&lock);
        for (int k = 0; k < CHANS; k++) {
            struct chan *c = &chans[k];
            if (!c->used || c->state != ACTIVE_PLAYING) continue;
            float gl, gr; gains(c, &gl, &gr);
            double step = (double)(c->freq > 0 ? c->freq : c->rate) / OUT_RATE;
            for (int i = 0; i < frames; i++) {
                while (c->pos >= (double)(c->blk_at + c->blk_n)) {
                    if (src_read(c)) continue;
                    if (c->flags & F_LOOP) { src_seek(c, 0); c->pos = 0; if (!src_read(c)) { c->state = ACTIVE_STOPPED; break; } }
                    else { c->state = ACTIVE_STOPPED; c->ended = 1; break; }
                }
                if (c->state != ACTIVE_PLAYING) break;
                if (c->pos < (double)c->blk_at) c->pos = (double)c->blk_at;
                uint32_t f = (uint32_t)(c->pos - (double)c->blk_at);
                float l = c->blk[f * c->ch], r = c->ch == 2 ? c->blk[f * 2 + 1] : l;
                if (c->flags & F_3D) l = r = (l + r) * 0.5f;
                acc[2 * i] += l * gl; acc[2 * i + 1] += r * gr;
                c->pos += step;
            }
        }
        pthread_mutex_unlock(&lock);
        static int tell = -1, done, live; static float peak; if (tell < 0) tell = getenv("SA_AUDIO_TRACE") != NULL;
        if (tell) {                                          /* every five seconds: is anything coming out? */
            live = 0; for (int k = 0; k < CHANS; k++) live += chans[k].used && chans[k].state == ACTIVE_PLAYING;
            for (int i = 0; i < 2 * frames; i++) if (fabsf(acc[i]) > peak) peak = fabsf(acc[i]);
            if ((done += frames) >= OUT_RATE * 5) { LOG("script audio: %d playing, peak level %.0f of 32767", live, peak); done = 0; peak = 0; }
        }
        for (int i = 0; i < 2 * frames; i++) out[i] = acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : (int16_t)acc[i];
        SDL_PutAudioStreamData(s, out, frames * 4);
        additional -= frames * 4;
    }
}
static void start_output(void)
{
    if (out_stream) return;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
    SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, OUT_RATE };
    out_stream = SDL_OpenAudioDeviceStream(loader_audio_device(), &spec, mixer, NULL);
    if (!out_stream) { LOG("script audio: cannot open an audio device (%s)", SDL_GetError()); return; }
    SDL_ResumeAudioStreamDevice(out_stream);
    LOG("script audio: playing audio files for CLEO scripts");
}

SFN(b_true) { (void)a; last_error = BASS_OK; return 1; }
SFN(b_no_handle) { (void)a; last_error = BASS_ERROR_HANDLE; return 0; }
SFN(b_no_stream) { (void)a; last_error = BASS_ERROR_FILEFORM; return 0; }      /* internet radio and script-fed streams */
SFN(b_StreamCreateFile)                       /* (mem, file, offset 64, length 64, flags) */
{
    if (a[0] || !a[1]) { last_error = BASS_ERROR_FILEFORM; return 0; }
    char path[4096]; loader_host_path(P(a[1]), path, 0);
    struct chan t; memset(&t, 0, sizeof t);
    SDL_IOStream *io = SDL_IOFromFile(path, "rb");
    if (!io) { last_error = BASS_ERROR_FILEOPEN; return 0; }
    uint8_t magic[12] = {0}; SDL_ReadIO(io, magic, 12); SDL_CloseIO(io);
    if (!memcmp(magic, "RIFF", 4) && !memcmp(magic + 8, "WAVE", 4)) {
        SDL_AudioSpec spec; uint8_t *buf; uint32_t len;
        if (!SDL_LoadWAV(path, &spec, &buf, &len)) { last_error = BASS_ERROR_FILEFORM; return 0; }
        SDL_AudioSpec want = { SDL_AUDIO_S16, spec.channels >= 2 ? 2 : 1, spec.freq }; uint8_t *conv; int clen;
        bool ok = SDL_ConvertAudioSamples(&spec, buf, (int)len, &want, &conv, &clen);
        SDL_free(buf);
        if (!ok) { last_error = BASS_ERROR_FILEFORM; return 0; }
        t.mem = (int16_t *)conv; t.rate = want.freq; t.ch = want.channels; t.total = (uint64_t)clen / (2 * t.ch);
    } else if (!memcmp(magic, "OggS", 4)) {
        if (ov_fopen(path, &t.vf)) { last_error = BASS_ERROR_FILEFORM; return 0; }
        vorbis_info *vi = ov_info(&t.vf, -1);
        if (!vi || vi->channels > 2) { ov_clear(&t.vf); last_error = BASS_ERROR_FILEFORM; return 0; }
        t.is_ogg = 1; t.rate = vi->rate; t.ch = vi->channels; ogg_int64_t n = ov_pcm_total(&t.vf, -1); t.total = n > 0 ? (uint64_t)n : 0;
    } else {
        int err = 0, ch = 0, enc = 0; long rate = 0;
        if (!mp_load()) { last_error = BASS_ERROR_FILEFORM; return 0; }
        void *mh = mp.new_(NULL, &err);
        if (!mh) { last_error = BASS_ERROR_FILEFORM; return 0; }
        if (mp.open(mh, path) || mp.getformat(mh, &rate, &ch, &enc) || rate <= 0) { mp.delete_(mh); last_error = BASS_ERROR_FILEFORM; return 0; }
        ch = ch >= 2 ? 2 : 1;
        mp.format_none(mh); mp.format(mh, rate, ch, 0xd0);   /* signed 16-bit */
        t.mh = mh; t.rate = rate; t.ch = ch; long n = mp.length(mh); t.total = n > 0 ? (uint64_t)n : 0;
    }
    pthread_mutex_lock(&lock);
    int k; for (k = 0; k < CHANS && chans[k].used; k++) ;
    if (k == CHANS) { pthread_mutex_unlock(&lock); src_close(&t); last_error = 18; return 0; }
    t.used = 1; t.flags = a[6]; t.vol = 1; t.mind = 1; t.maxd = 1e9f; t.state = ACTIVE_STOPPED;
    t.handle = 0xb0000000u | (next_gen++ & 0xfffff) << 8 | (uint32_t)k;
    chans[k] = t;
    pthread_mutex_unlock(&lock);
    start_output();
    static int tell = -1; if (tell < 0) tell = getenv("SA_AUDIO_TRACE") != NULL;
    if (tell) LOG("script audio: opened %s (%ld Hz, %d channels, %.1f s%s)", path, t.rate, t.ch, (double)t.total / (double)t.rate, t.flags & F_3D ? ", 3D" : "");
    last_error = BASS_OK;
    return t.handle;
}
SFN(b_StreamFree)
{
    pthread_mutex_lock(&lock);
    struct chan *c = find(a[0]); if (c) { src_close(c); c->used = 0; }
    pthread_mutex_unlock(&lock);
    return c != NULL;
}
SFN(b_ChannelPlay)                            /* (handle, restart) */
{
    pthread_mutex_lock(&lock);
    struct chan *c = find(a[0]);
    if (c) { if (a[1] || c->ended) { src_seek(c, 0); c->pos = 0; c->ended = 0; } c->state = ACTIVE_PLAYING; }
    pthread_mutex_unlock(&lock);
    return c != NULL;
}
SFN(b_ChannelPause) { pthread_mutex_lock(&lock); struct chan *c = find(a[0]); if (c && c->state == ACTIVE_PLAYING) c->state = ACTIVE_PAUSED; pthread_mutex_unlock(&lock); return c != NULL; }
SFN(b_ChannelStop) { pthread_mutex_lock(&lock); struct chan *c = find(a[0]); if (c) c->state = ACTIVE_STOPPED; pthread_mutex_unlock(&lock); return c != NULL; }
SFN(b_ChannelIsActive) { struct chan *c = find(a[0]); return c ? (uint32_t)c->state : 0; }
SFN(b_ChannelFlags)                           /* (handle, flags, mask) -> the flags now */
{
    struct chan *c = find(a[0]); if (!c) return 0xffffffff;
    uint32_t mask = a[2] & (F_LOOP | F_MUTEMAX);
    c->flags = (c->flags & ~mask) | (a[1] & mask);
    return c->flags;
}
static float argf(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
SFN(b_ChannelSetAttribute)                    /* (handle, attribute, float): 1 frequency, 2 volume, 3 pan */
{
    struct chan *c = find(a[0]); if (!c) return 0;
    float v = argf(a[2]);
    if (a[1] == 1) c->freq = v; else if (a[1] == 2) c->vol = v < 0 ? 0 : v; else if (a[1] == 3) c->pan = v;
    else { last_error = BASS_ERROR_ILLPARAM; return 0; }
    return 1;
}
SFN(b_ChannelGetAttribute)
{
    struct chan *c = find(a[0]); if (!c) return 0;
    float v;
    if (a[1] == 1) v = c->freq > 0 ? c->freq : (float)c->rate; else if (a[1] == 2) v = c->vol; else if (a[1] == 3) v = c->pan;
    else { last_error = BASS_ERROR_ILLPARAM; return 0; }
    memcpy(P(a[2]), &v, 4);
    return 1;
}
SFN(b_ChannelSet3DPosition)                   /* (handle, position, orientation, velocity) */
{
    struct chan *c = find(a[0]); if (!c) return 0;
    if (a[1]) memcpy(c->p, P(a[1]), 12);
    return 1;
}
SFN(b_ChannelSet3DAttributes)                 /* (handle, mode, min, max, inner angle, outer angle, outer volume) */
{
    struct chan *c = find(a[0]); if (!c) return 0;
    float mn = argf(a[2]), mx = argf(a[3]);
    if (mn >= 0) c->mind = mn;
    if (mx >= 0) c->maxd = mx;
    return 1;
}
SFN(b_Set3DPosition)                          /* (position, velocity, front, top) */
{
    pthread_mutex_lock(&lock);
    if (a[0]) memcpy(ear.p, P(a[0]), 12);
    if (a[2] && a[3]) { memcpy(ear.front, P(a[2]), 12); memcpy(ear.top, P(a[3]), 12); }
    pthread_mutex_unlock(&lock);
    return 1;
}
SFN(b_Set3DFactors) { float d = argf(a[0]), r = argf(a[1]); if (d > 0) ear.distf = d; if (r >= 0) ear.rolloff = r; return 1; }
static uint64_t bytes_of(const struct chan *c, double frames) { return (uint64_t)frames * (uint64_t)(c->ch * 2); }
SFN(b_ChannelGetLength) { struct chan *c = find(a[0]); return c ? bytes_of(c, (double)c->total) : ~0ull; }
SFN(b_ChannelGetPosition) { struct chan *c = find(a[0]); return c ? bytes_of(c, c->pos) : ~0ull; }
SFN(b_ChannelSetPosition)                     /* (handle, position 64, mode) */
{
    pthread_mutex_lock(&lock);
    struct chan *c = find(a[0]);
    if (c) { uint64_t f = ((uint64_t)a[2] << 32 | a[1]) / (uint64_t)(c->ch * 2); if (c->total && f > c->total) f = c->total; src_seek(c, f); c->pos = (double)f; c->ended = 0; }
    pthread_mutex_unlock(&lock);
    return c != NULL;
}
SFN(b_ChannelBytes2Seconds)                   /* (handle, position 64) -> double */
{
    struct chan *c = find(a[0]);
    return_double(c ? (double)((uint64_t)a[2] << 32 | a[1]) / (double)(c->ch * 2) / (double)c->rate : -1.0);
    return 0;
}
SFN(b_ChannelSeconds2Bytes)                   /* (handle, double) */
{
    struct chan *c = find(a[0]); if (!c) return ~0ull;
    double sec; memcpy(&sec, &a[1], 8);
    return bytes_of(c, sec * (double)c->rate);
}
SFN(b_GetVersion) { (void)a; return 0x02041203; }           /* 2.4.18.3, the least CLEO 5 accepts */
SFN(b_ErrorGetCode) { (void)a; return (uint32_t)last_error; }
SFN(b_GetDeviceInfo)                          /* { name, driver, flags } */
{
    static char *name;
    if (a[0] != 1) { last_error = 23; return 0; }
    if (!name) { name = lalloc(16, 1); strcpy(name, "Default"); }
    uint32_t *d = P(a[1]);
    d[0] = G(name); d[1] = G(name + 7); d[2] = 1 | 2;       /* enabled, default */
    return 1;
}
SFN(b_GetInfo) { uint32_t *d = P(a[0]); memset(d, 0, 56); d[12] = 2; d[13] = 44100; return 1; }

#define B "bass.dll"
const struct import_def bass_defs[] = {
    {B,"BASS_Init",5,b_true}, {B,"BASS_Free",0,b_true}, {B,"BASS_GetVersion",0,b_GetVersion}, {B,"BASS_ErrorGetCode",0,b_ErrorGetCode},
    {B,"BASS_GetDeviceInfo",2,b_GetDeviceInfo}, {B,"BASS_GetInfo",1,b_GetInfo},
    {B,"BASS_Set3DPosition",4,b_Set3DPosition}, {B,"BASS_Set3DFactors",3,b_Set3DFactors}, {B,"BASS_Apply3D",0,b_true},
    {B,"BASS_StreamCreate",5,b_no_handle}, {B,"BASS_StreamCreateURL",5,b_no_stream}, {B,"BASS_StreamCreateFile",7,b_StreamCreateFile},
    {B,"BASS_StreamFree",1,b_StreamFree}, {B,"BASS_ChannelFree",1,b_StreamFree}, {B,"BASS_ChannelPlay",2,b_ChannelPlay}, {B,"BASS_ChannelPause",1,b_ChannelPause},
    {B,"BASS_ChannelStop",1,b_ChannelStop},
    {B,"BASS_ChannelFlags",3,b_ChannelFlags}, {B,"BASS_ChannelSetPosition",4,b_ChannelSetPosition}, {B,"BASS_ChannelSet3DPosition",4,b_ChannelSet3DPosition},
    {B,"BASS_ChannelSetAttribute",3,b_ChannelSetAttribute}, {B,"BASS_ChannelGetAttribute",3,b_ChannelGetAttribute}, {B,"BASS_ChannelIsActive",1,b_ChannelIsActive},
    {B,"BASS_ChannelSet3DAttributes",7,b_ChannelSet3DAttributes}, {B,"BASS_ChannelBytes2Seconds",3,b_ChannelBytes2Seconds}, {B,"BASS_ChannelGetLength",2,b_ChannelGetLength},
    {B,"BASS_SetConfig",2,b_true}, {B,"BASS_ChannelSeconds2Bytes",3,b_ChannelSeconds2Bytes}, {B,"BASS_ChannelGetPosition",2,b_ChannelGetPosition},
};
const int bass_def_count = sizeof bass_defs / sizeof bass_defs[0];
