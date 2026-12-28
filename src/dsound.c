/* DirectSound on top of SDL audio. Every secondary buffer the game creates
 * is a PCM clip in guest memory; a mixer running on SDL's audio thread
 * resamples, pans and sums the playing ones into a 44.1 kHz stereo stream.
 * 3D buffers get distance attenuation and left/right placement relative to
 * the listener, the game's EAX reverb is approximated and its equaliser
 * effect applied. Doppler is not implemented. */
#include "loader.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN(name) uint64_t name(uint32_t *a)
#define SFN(name) static uint64_t name(uint32_t *a)
#define E_NOINTERFACE 0x80004002u
#define E_PROP_UNSUPPORTED 0x80070490u
#define OUT_RATE 44100
#define DSBCAPS_PRIMARY 0x1
#define DSBCAPS_MUTE3DATMAX 0x20000

struct sample { int refs; uint32_t size; uint8_t data[]; };          /* shared by duplicated buffers */
#define EQ_BANDS 4
struct buffer {
    struct sample *smp; uint32_t flags, frequency, rate; int playing, looping; double pos;   /* pos in frames */
    int32_t volume, pan; uint16_t channels, bits; uint8_t format[18];
    int is3d; float p[3], mind, maxd; uint32_t mode;
    float send;                                             /* EAX: how much of this sound feeds the reverb */
    int eq_on; uint32_t eq_rate;                                                          /* parametric equalisers: any band on, coefficients current */
    struct eq_band { float center, bw, gain, c[5], z[2][2]; } eq[EQ_BANDS];
    struct buffer *next, *prev;
};
static struct { float p[3], front[3], top[3], rolloff; } listener = { {0,0,0}, {0,0,1}, {0,1,0}, 1.0f };
static struct buffer *playing_list;                                    /* all secondary buffers */
static pthread_mutex_t mix_lock = PTHREAD_MUTEX_INITIALIZER;
static SDL_AudioStream *stream;
/* The playback device to open: the system's default, or with -audiodevice NAME (SA_AUDIO_DEVICE=NAME) the first one
 * whose name contains NAME, letter case ignored. An unknown name lists what there is and falls back to the default. */
static SDL_AudioDeviceID out_device(void)
{
    static SDL_AudioDeviceID chosen; static int looked;
    if (looked) return chosen ? chosen : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    looked = 1;
    const char *want = opt.audio_device ? opt.audio_device : getenv("SA_AUDIO_DEVICE");
    if (!want || !*want) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int n = 0; SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    for (int i = 0; ids && i < n && !chosen; i++) { const char *nm = SDL_GetAudioDeviceName(ids[i]); if (nm && SDL_strcasestr(nm, want)) { chosen = ids[i]; fprintf(stderr, "[sa] sound goes to \"%s\"\n", nm); } }
    if (!chosen) {
        fprintf(stderr, "[sa] no sound output has \"%s\" in its name; using the default. The outputs are:\n", want);
        for (int i = 0; ids && i < n; i++) fprintf(stderr, "[sa]   %s\n", SDL_GetAudioDeviceName(ids[i]));
    }
    SDL_free(ids);
    return chosen ? chosen : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
}

/* ---- reverb ---------------------------------------------------------------
 * The game drives an EAX 4 reverb: it picks an environment, sets the reverb's overall level
 * and tells each 3D sound how much to send into it. This is a small reverb of the classic
 * comb-and-allpass kind, steered by the decay time, high-frequency damping and levels of the
 * chosen environment. It approximates the character of each environment; it does not try to
 * reproduce a sound card's EAX output exactly. */
struct preset { short room_hf; float decay, hf_ratio; short reflections; float refl_delay; short reverb; float reverb_delay; };
/* The standard EAX environments, in EAX order (generic, padded cell, room, bathroom, ...). */
static const struct preset presets[26] = {
    { -100, 1.49f, 0.83f, -2602, 0.007f, 200, 0.011f },    { -6000, 0.17f, 0.10f, -1204, 0.001f, 207, 0.002f },
    { -454, 0.40f, 0.83f, -1646, 0.002f, 53, 0.003f },     { -1200, 1.49f, 0.54f, -370, 0.007f, 1030, 0.011f },
    { -6000, 0.50f, 0.10f, -1376, 0.003f, -1104, 0.004f }, { -300, 2.31f, 0.64f, -711, 0.012f, 83, 0.017f },
    { -476, 4.32f, 0.59f, -789, 0.020f, -289, 0.030f },    { -500, 3.92f, 0.70f, -1230, 0.020f, -2, 0.029f },
    { 0, 2.91f, 1.30f, -602, 0.015f, -302, 0.022f },       { -698, 7.24f, 0.33f, -1166, 0.020f, 16, 0.030f },
    { -1000, 10.05f, 0.23f, -602, 0.020f, 198, 0.030f },   { -4000, 0.30f, 0.10f, -1831, 0.002f, -1630, 0.030f },
    { -300, 1.49f, 0.59f, -1219, 0.007f, 441, 0.011f },    { -237, 2.70f, 0.79f, -1214, 0.013f, 395, 0.020f },
    { -270, 1.49f, 0.86f, -1204, 0.007f, -4, 0.011f },     { -3300, 1.49f, 0.54f, -2560, 0.162f, -613, 0.088f },
    { -800, 1.49f, 0.67f, -2273, 0.007f, -2217, 0.011f },  { -2500, 1.49f, 0.21f, -2780, 0.300f, -2014, 0.100f },
    { -1000, 1.49f, 0.83f, -10000, 0.061f, 500, 0.025f },  { -2000, 1.49f, 0.50f, -2466, 0.179f, -2514, 0.100f },
    { 0, 1.65f, 1.50f, -1363, 0.008f, -1153, 0.012f },     { -1000, 2.81f, 0.14f, 429, 0.014f, 648, 0.021f },
    { -4000, 1.49f, 0.10f, -449, 0.007f, 1700, 0.011f },   { 0, 8.39f, 1.39f, -115, 0.002f, 2886, 0.030f },
    { -400, 17.23f, 0.56f, -1713, 0.020f, -613, 0.030f },  { -151, 7.56f, 0.91f, -626, 0.020f, 774, 0.030f },
};
#define NCOMB 8
#define NALL 4
#define PREDELAY 32768
static const int comb_len[NCOMB] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 }, all_len[NALL] = { 556, 441, 341, 225 };
static struct {
    struct preset p; int room, environment, dirty, enabled;
    float comb[2][NCOMB][1617 + 24], comb_lp[2][NCOMB], comb_fb[NCOMB], damp; int comb_i[2][NCOMB];
    float all[2][NALL][556 + 24]; int all_i[2][NALL];
    float pre[PREDELAY], in_lp; int pre_i, late_tap, early_tap[2]; float late_gain, early_gain, in_damp;
} rv = { .room = -10000 };
static float millibel(float mb) { return mb <= -10000 ? 0 : powf(10.0f, mb / 2000.0f); }

static void reverb_update(void)                             /* with mix_lock held */
{
    rv.dirty = 0;
    float decay = rv.p.decay < 0.1f ? 0.1f : rv.p.decay > 20 ? 20 : rv.p.decay;
    float hf = rv.p.hf_ratio < 0.1f ? 0.1f : rv.p.hf_ratio > 1 ? 1 : rv.p.hf_ratio;
    float ratio = 1;
    for (int i = 0; i < NCOMB; i++) {
        float t = comb_len[i] / (float)OUT_RATE;
        rv.comb_fb[i] = powf(10.0f, -3.0f * t / decay);
        if (i == NCOMB / 2) ratio = powf(10.0f, -3.0f * t / (decay * hf)) / rv.comb_fb[i];   /* extra loss per pass at high frequencies */
    }
    rv.damp = (1 - ratio) / (1 + ratio);
    rv.in_damp = 1 - millibel(rv.p.room_hf) * 0.9f;         /* dull environments also receive less treble */
    if (rv.in_damp > 0.95f) rv.in_damp = 0.95f;
    rv.late_tap = (int)((rv.p.refl_delay + rv.p.reverb_delay) * OUT_RATE);
    rv.early_tap[0] = (int)(rv.p.refl_delay * OUT_RATE) + 1; rv.early_tap[1] = (int)(rv.p.refl_delay * 1.37f * OUT_RATE) + 1;
    if (rv.late_tap >= PREDELAY) rv.late_tap = PREDELAY - 1;
    if (rv.early_tap[1] >= PREDELAY) rv.early_tap[1] = PREDELAY - 1;
    /* The comb bank rings louder the longer it decays; the divisor keeps long halls from swamping the mix. */
    rv.late_gain = millibel(rv.room + rv.p.reverb) * 0.05f / sqrtf(decay < 1 ? 1 : decay);
    rv.early_gain = millibel(rv.room + rv.p.reflections) * 0.5f;
    float strength = opt.reverb ? (opt.reverb - 1) / 100.0f : 1.0f;      /* -reverb N */
    rv.late_gain *= strength; rv.early_gain *= strength;
    rv.enabled = rv.room > -10000 && strength > 0 && !getenv("SA_NO_REVERB");
}
/* in: mono send, frames samples. out: interleaved stereo, added to. */
static void reverb_process(const float *in, float *out, int frames)
{
    if (rv.dirty) reverb_update();
    if (!rv.enabled) return;
    for (int n = 0; n < frames; n++) {
        rv.in_lp = in[n] * (1 - rv.in_damp) + rv.in_lp * rv.in_damp;
        rv.pre[rv.pre_i] = rv.in_lp;
        float x = rv.pre[(rv.pre_i - rv.late_tap) & (PREDELAY - 1)];
        for (int c = 0; c < 2; c++) {
            float sum = 0;
            for (int i = 0; i < NCOMB; i++) {
                int len = comb_len[i] + c * 23, *k = &rv.comb_i[c][i];
                float y = rv.comb[c][i][*k];
                rv.comb_lp[c][i] = y * (1 - rv.damp) + rv.comb_lp[c][i] * rv.damp;
                rv.comb[c][i][*k] = x + rv.comb_lp[c][i] * rv.comb_fb[i];
                if (++*k >= len) *k = 0;
                sum += y;
            }
            for (int i = 0; i < NALL; i++) {
                int len = all_len[i] + c * 23, *k = &rv.all_i[c][i];
                float d = rv.all[c][i][*k], y = d - sum;
                rv.all[c][i][*k] = sum + d * 0.5f;
                if (++*k >= len) *k = 0;
                sum = y;
            }
            out[2 * n + c] += sum * rv.late_gain + rv.pre[(rv.pre_i - rv.early_tap[c]) & (PREDELAY - 1)] * rv.early_gain;
        }
        rv.pre_i = (rv.pre_i + 1) & (PREDELAY - 1);
    }
}

/* Parametric equalisers (IDirectSoundFXParamEq): peaking filters applied in the mixer. A buffer can carry several
 * (SetFX takes a list; the game's radio puts two on its stream and sets them to the same 80 Hz cut for a motorbike,
 * so the two add up), one band per effect index. */
static void eq_update(struct buffer *b, uint32_t rate)
{
    b->eq_rate = rate;
    for (int n = 0; n < EQ_BANDS; n++) {
        struct eq_band *e = &b->eq[n];
        float w = 6.2831853f * e->center / rate, A = powf(10.0f, e->gain / 40.0f);
        if (e->gain == 0 || w <= 0 || w >= 3.0f) { e->c[0] = 1; e->c[1] = e->c[2] = e->c[3] = e->c[4] = 0; continue; }
        float alpha = sinf(w) * sinhf(0.34657359f * (e->bw / 12.0f) * w / sinf(w)), a0 = 1 + alpha / A;
        e->c[0] = (1 + alpha * A) / a0; e->c[1] = -2 * cosf(w) / a0; e->c[2] = (1 - alpha * A) / a0;
        e->c[3] = e->c[1]; e->c[4] = (1 - alpha / A) / a0;
    }
}
static inline float eq_run(struct buffer *b, int ch, float x)
{
    for (int n = 0; n < EQ_BANDS; n++) {
        struct eq_band *e = &b->eq[n]; float *z = e->z[ch], y = e->c[0] * x + z[0];
        z[0] = e->c[1] * x - e->c[3] * y + z[1];
        z[1] = e->c[2] * x - e->c[4] * y;
        x = y;
    }
    return x;
}

/* ---- mixer -------------------------------------------------------------- */
static void gains(const struct buffer *b, float *gl, float *gr)
{
    float g = powf(10.0f, b->volume / 2000.0f) * 0.6f, l = 1, r = 1;
    if (b->pan < 0) r = powf(10.0f, b->pan / 2000.0f); else if (b->pan > 0) l = powf(10.0f, -b->pan / 2000.0f);
    if (b->is3d && b->mode != 2) {
        float rel[3], d;
        for (int i = 0; i < 3; i++) rel[i] = b->p[i] - (b->mode == 1 ? 0 : listener.p[i]);
        d = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
        float mind = b->mind > 0 ? b->mind : 1, dc = d < mind ? mind : d > b->maxd ? b->maxd : d;
        g *= mind / (mind + listener.rolloff * (dc - mind));
        if (d > b->maxd && (b->flags & DSBCAPS_MUTE3DATMAX)) g = 0;
        if (d > 1e-4f) {
            const float *t = listener.top, *f = listener.front;        /* right = top x front */
            float right[3] = { t[1] * f[2] - t[2] * f[1], t[2] * f[0] - t[0] * f[2], t[0] * f[1] - t[1] * f[0] };
            float x = (rel[0] * right[0] + rel[1] * right[1] + rel[2] * right[2]) / d;
            if (b->mode == 1) x = rel[0] / d;
            x = x < -1 ? -1 : x > 1 ? 1 : x;
            float th = (x + 1) * 0.78539816f;
            l *= cosf(th) * 1.41421356f; r *= sinf(th) * 1.41421356f;
        }
    }
    *gl = g * l; *gr = g * r;
}

static inline float fetch(const struct buffer *b, uint32_t frame, int ch)
{
    const uint8_t *d = b->smp->data + (size_t)frame * (b->channels * b->bits / 8);
    if (b->channels == 1) ch = 0;
    return b->bits == 8 ? (float)((d[ch] - 128) << 8) : (float)((const int16_t *)d)[ch];
}

static void SDLCALL mix(void *user, SDL_AudioStream *s, int additional, int total)
{
    static float acc[2 * 4096], send[4096]; static int16_t out[2 * 4096];
    while (additional > 0) {
        int frames = additional / 4 > 4096 ? 4096 : additional / 4;
        if (!frames) break;
        memset(acc, 0, sizeof(float) * 2 * frames);
        memset(send, 0, sizeof(float) * frames);
        pthread_mutex_lock(&mix_lock);
        for (struct buffer *b = playing_list; b; b = b->next) {
            if (!b->playing || !b->smp || !b->channels) continue;
            uint32_t total_frames = b->smp->size / (b->channels * b->bits / 8);
            if (!total_frames) continue;
            double step = (double)(b->frequency ? b->frequency : b->rate) / OUT_RATE;
            float gl, gr; gains(b, &gl, &gr);
            if (b->eq_on && !b->eq_rate) eq_update(b, OUT_RATE);
            float sg = rv.enabled ? b->send * 0.5f : 0;   /* only sounds the game gave a send level feed the reverb */
            for (int i = 0; i < frames; i++) {
                if (b->pos >= total_frames) {
                    if (!b->looping) { b->playing = 0; b->pos = 0; break; }
                    b->pos = fmod(b->pos, total_frames);
                }
                uint32_t f = (uint32_t)b->pos;
                float l = fetch(b, f, 0), r = fetch(b, f, 1);
                if (b->eq_on) { l = eq_run(b, 0, l); r = b->channels == 2 ? eq_run(b, 1, r) : l; }
                acc[2 * i] += l * gl; acc[2 * i + 1] += r * gr;
                send[i] += (l * gl + r * gr) * sg;
                b->pos += step;
            }
        }
        static int wet_only = -1; if (wet_only < 0) wet_only = getenv("SA_REVERB_ONLY") != NULL;   /* debugging: hear the reverb alone */
        if (wet_only) memset(acc, 0, sizeof(float) * 2 * frames);
        reverb_process(send, acc, frames);
        pthread_mutex_unlock(&mix_lock);
        for (int i = 0; i < 2 * frames; i++) out[i] = acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : (int16_t)acc[i];
        SDL_PutAudioStreamData(s, out, frames * 4);
        additional -= frames * 4;
    }
}

SDL_AudioDeviceID loader_audio_device(void) { return out_device(); }

static void start_output(void)
{
    if (stream) return;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) { LOG("SDL audio is unavailable (%s): the game will be silent", SDL_GetError()); return; }
    SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, OUT_RATE };
    stream = SDL_OpenAudioDeviceStream(out_device(), &spec, mix, NULL);
    if (!stream) { LOG("cannot open an audio device (%s): the game will be silent", SDL_GetError()); return; }
    SDL_ResumeAudioStreamDevice(stream);
    LOG("DirectSound: mixing to SDL audio, 44.1 kHz stereo");
}

/* ---- shared helpers ----------------------------------------------------- */
SFN(ok) { return 0; }
SFN(get_dword_zero) { if (a[1]) *(uint32_t *)P(a[1]) = 0; return 0; }
SFN(get_vector) { if (a[1]) memset(P(a[1]), 0, 12); return 0; }
SFN(get_float_one) { float one = 1.0f; memcpy(P(a[1]), &one, 4); return 0; }
static float argf(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static uint64_t sub_QueryInterface(uint32_t *a);
static uint64_t sub_Release(uint32_t *a);
static void buffer_release(uint32_t obj);
/* Companion objects (3D buffer, listener, property set) keep a reference on the buffer they came from. */
#define PARENT(a) (*(uint32_t *)COM_DATA((a)[0]))
#define PBUF(a) ((struct buffer *)COM_DATA(PARENT(a)))

/* IKsPropertySet: no EAX or other property sets */
SFN(ks_unsupported) { return E_PROP_UNSUPPORTED; }
/* EAX 4 arrives as property sets: the reverb in effect slot 0, and per-sound send levels. */
SFN(ks_Set)
{
    uint32_t set = *(uint32_t *)P(a[1]), id = a[2];
    int32_t v = a[5] && a[6] >= 4 ? *(int32_t *)P(a[5]) : 0; float f; memcpy(&f, &v, 4);
    if (set == 0x1d4870ad) return 0;                         /* context: which slot is primary; there is only the one */
    pthread_mutex_lock(&mix_lock);
    uint64_t r = 0;
    if (set == 0xc4d79f1e) {                                 /* effect slot 0: the reverb */
        static int told; if (!told++) LOG("DirectSound: EAX reverb in use");
        if (getenv("SA_EAX_TRACE")) LOG("EAX reverb property %u = %d at %u ms", id, v, (unsigned)SDL_GetTicks());
        switch (id) {
        case 2: if ((uint32_t)v < 26) { rv.environment = v; rv.p = presets[v]; } break;
        case 5: rv.room = v; break;
        case 6: rv.p.room_hf = v; break;
        case 8: rv.p.decay = f; break;
        case 9: rv.p.hf_ratio = f; break;
        case 11: rv.p.reflections = v; break;
        case 12: rv.p.refl_delay = f; break;
        case 14: rv.p.reverb = v; break;
        case 15: rv.p.reverb_delay = f; break;
        default: break;                                      /* size, diffusion, panning, echo, modulation: not modelled */
        }
        rv.dirty = 1;
    }
    else if (set == 0x1b86b823) { if (id == 7) PBUF(a)->send = millibel(v); }   /* source: room send level */
    else r = E_PROP_UNSUPPORTED;
    pthread_mutex_unlock(&mix_lock);
    return r;
}
SFN(ks_QuerySupport)
{
    uint32_t set = *(uint32_t *)P(a[1]);
    if (set != 0x1d4870ad && set != 0xc4d79f1e && set != 0x1b86b823) return E_PROP_UNSUPPORTED;
    *(uint32_t *)P(a[3]) = 2;                               /* settable */
    return 0;
}
static const struct com_method ks_methods[] = {
    { 0, "QueryInterface", 3, sub_QueryInterface }, { 2, "Release", 1, sub_Release },
    { 3, "Get", 8, ks_unsupported }, { 4, "Set", 7, ks_Set }, { 5, "QuerySupport", 4, ks_QuerySupport },
};

/* IDirectSound3DListener */
SFN(l_GetAllParameters) { uint32_t *p = P(a[1]); memset(p + 1, 0, 60); return 0; }
SFN(l_GetOrientation) { memcpy(P(a[1]), listener.front, 12); memcpy(P(a[2]), listener.top, 12); return 0; }
SFN(l_GetPosition) { memcpy(P(a[1]), listener.p, 12); return 0; }
SFN(l_SetAllParameters)
{
    const float *p = P(a[1]);
    memcpy(listener.p, p + 1, 12); memcpy(listener.front, p + 7, 12); memcpy(listener.top, p + 10, 12); listener.rolloff = p[14];
    return 0;
}
SFN(l_SetOrientation) { for (int i = 0; i < 3; i++) { listener.front[i] = argf(a[1 + i]); listener.top[i] = argf(a[4 + i]); } return 0; }
SFN(l_SetPosition) { for (int i = 0; i < 3; i++) listener.p[i] = argf(a[1 + i]); return 0; }
SFN(l_SetRolloffFactor) { listener.rolloff = argf(a[1]); return 0; }
static const struct com_method listener_methods[] = {
    { 0, "QueryInterface", 3, sub_QueryInterface }, { 2, "Release", 1, sub_Release },
    { 3, "GetAllParameters", 2, l_GetAllParameters }, { 4, "GetDistanceFactor", 2, get_float_one }, { 5, "GetDopplerFactor", 2, get_float_one },
    { 6, "GetOrientation", 3, l_GetOrientation }, { 7, "GetPosition", 2, l_GetPosition }, { 8, "GetRolloffFactor", 2, get_float_one },
    { 9, "GetVelocity", 2, get_vector }, { 10, "SetAllParameters", 3, l_SetAllParameters }, { 11, "SetDistanceFactor", 3, ok },
    { 12, "SetDopplerFactor", 3, ok }, { 13, "SetOrientation", 8, l_SetOrientation }, { 14, "SetPosition", 5, l_SetPosition },
    { 15, "SetRolloffFactor", 3, l_SetRolloffFactor }, { 16, "SetVelocity", 5, ok }, { 17, "CommitDeferredSettings", 1, ok },
};

/* IDirectSound3DBuffer */
SFN(b3_GetAllParameters) { uint32_t *p = P(a[1]); memset(p + 1, 0, 60); return 0; }
SFN(b3_GetConeAngles) { *(uint32_t *)P(a[1]) = 360; *(uint32_t *)P(a[2]) = 360; return 0; }
SFN(b3_GetPosition) { memcpy(P(a[1]), PBUF(a)->p, 12); return 0; }
SFN(b3_GetMin) { memcpy(P(a[1]), &PBUF(a)->mind, 4); return 0; }
SFN(b3_GetMax) { memcpy(P(a[1]), &PBUF(a)->maxd, 4); return 0; }
SFN(b3_GetMode) { *(uint32_t *)P(a[1]) = PBUF(a)->mode; return 0; }
SFN(b3_SetAllParameters)
{
    const float *p = P(a[1]); struct buffer *b = PBUF(a);
    memcpy(b->p, p + 1, 12); b->mind = p[13]; b->maxd = p[14]; b->mode = ((const uint32_t *)p)[15];
    return 0;
}
SFN(b3_SetPosition) { for (int i = 0; i < 3; i++) PBUF(a)->p[i] = argf(a[1 + i]); return 0; }
SFN(b3_SetMin) { PBUF(a)->mind = argf(a[1]); return 0; }
SFN(b3_SetMax) { PBUF(a)->maxd = argf(a[1]); return 0; }
SFN(b3_SetMode) { PBUF(a)->mode = a[1]; return 0; }
static const struct com_method buffer3d_methods[] = {
    { 0, "QueryInterface", 3, sub_QueryInterface }, { 2, "Release", 1, sub_Release },
    { 3, "GetAllParameters", 2, b3_GetAllParameters }, { 4, "GetConeAngles", 3, b3_GetConeAngles }, { 5, "GetConeOrientation", 2, get_vector },
    { 6, "GetConeOutsideVolume", 2, get_dword_zero }, { 7, "GetMaxDistance", 2, b3_GetMax }, { 8, "GetMinDistance", 2, b3_GetMin },
    { 9, "GetMode", 2, b3_GetMode }, { 10, "GetPosition", 2, b3_GetPosition }, { 11, "GetVelocity", 2, get_vector },
    { 12, "SetAllParameters", 3, b3_SetAllParameters }, { 13, "SetConeAngles", 4, ok }, { 14, "SetConeOrientation", 5, ok },
    { 15, "SetConeOutsideVolume", 3, ok }, { 16, "SetMaxDistance", 3, b3_SetMax }, { 17, "SetMinDistance", 3, b3_SetMin },
    { 18, "SetMode", 3, b3_SetMode }, { 19, "SetPosition", 5, b3_SetPosition }, { 20, "SetVelocity", 5, ok },
};

static uint32_t companion(uint32_t buffer_obj, uint32_t iid)
{
    uint32_t obj = 0;
    if (iid == 0x279afa84) obj = com_new("IDirectSound3DListener", listener_methods, sizeof listener_methods / sizeof *listener_methods, 18, 4);
    else if (iid == 0x279afa86) obj = com_new("IDirectSound3DBuffer", buffer3d_methods, sizeof buffer3d_methods / sizeof *buffer3d_methods, 21, 4);
    else if (iid == 0x31efac30) obj = com_new("IKsPropertySet", ks_methods, sizeof ks_methods / sizeof *ks_methods, 6, 4);
    if (obj) { *(uint32_t *)COM_DATA(obj) = buffer_obj; ((uint32_t *)P(buffer_obj))[1]++; }
    return obj;
}
static uint64_t sub_QueryInterface(uint32_t *a)
{
    uint32_t iid = *(uint32_t *)P(a[1]), obj = companion(PARENT(a), iid);
    *(uint32_t *)P(a[2]) = obj;
    if (!obj) LOG("sound object: unknown interface {%08x-...} requested", iid);
    return obj ? 0 : E_NOINTERFACE;
}
static uint64_t sub_Release(uint32_t *a)
{
    uint32_t *o = P(a[0]);
    if (o[1] && --o[1]) return o[1];
    buffer_release(PARENT(a));
    lfree(o);
    return 0;
}

/* ---- IDirectSoundBuffer8 ------------------------------------------------ */
#define BUF(a) ((struct buffer *)COM_DATA((a)[0]))
static uint32_t frame_bytes(const struct buffer *b) { return b->channels ? b->channels * b->bits / 8 : 1; }

static void set_format(struct buffer *b, const uint8_t *wfx)
{
    memcpy(b->format, wfx, 18);
    b->channels = *(uint16_t *)(wfx + 2); b->rate = *(uint32_t *)(wfx + 4); b->bits = *(uint16_t *)(wfx + 14);
    if (b->bits != 8 && b->bits != 16) b->channels = 0;      /* not mixable */
}
static void buffer_release(uint32_t obj)
{
    uint32_t *o = P(obj); struct buffer *b = COM_DATA(obj);
    if (o[1] && --o[1]) return;
    pthread_mutex_lock(&mix_lock);
    if (b->prev) b->prev->next = b->next; else if (playing_list == b) playing_list = b->next;
    if (b->next) b->next->prev = b->prev;
    if (b->smp && !--b->smp->refs) lfree(b->smp);
    pthread_mutex_unlock(&mix_lock);
    lfree(o);
}
SFN(b_QueryInterface)
{
    uint32_t iid = *(uint32_t *)P(a[1]), obj = companion(a[0], iid);
    if (iid == 0x279afa86) BUF(a)->is3d = 1;
    if (!obj && (iid == 0x279afa85 || iid == 0x6825a449 || iid == 0)) { ((uint32_t *)P(a[0]))[1]++; obj = a[0]; }   /* IDirectSoundBuffer(8), IUnknown */
    *(uint32_t *)P(a[2]) = obj;
    if (!obj) LOG("sound buffer: unknown interface {%08x-...} requested", iid);
    return obj ? 0 : E_NOINTERFACE;
}
SFN(b_Release) { uint32_t left = ((uint32_t *)P(a[0]))[1]; buffer_release(a[0]); return left ? left - 1 : 0; }
SFN(b_GetCaps) { uint32_t *c = P(a[1]); c[1] = BUF(a)->flags; c[2] = BUF(a)->smp ? BUF(a)->smp->size : 0; c[3] = 0; c[4] = 0; return 0; }
SFN(b_GetCurrentPosition)
{
    struct buffer *b = BUF(a);
    uint32_t size = b->smp ? b->smp->size : 0, play = (uint32_t)b->pos * frame_bytes(b);
    if (size) play %= size;
    if (a[1]) *(uint32_t *)P(a[1]) = play;
    if (a[2]) *(uint32_t *)P(a[2]) = size ? (play + frame_bytes(b) * (b->rate / 50)) % size : 0;   /* write cursor leads by 20 ms */
    return 0;
}
SFN(b_GetFormat) { uint32_t n = a[2] < 18 ? a[2] : 18; if (a[1]) memcpy(P(a[1]), BUF(a)->format, n); if (a[3]) *(uint32_t *)P(a[3]) = 18; return 0; }
SFN(b_GetVolume) { *(int32_t *)P(a[1]) = BUF(a)->volume; return 0; }
SFN(b_GetPan) { *(int32_t *)P(a[1]) = BUF(a)->pan; return 0; }
SFN(b_GetFrequency) { *(uint32_t *)P(a[1]) = BUF(a)->frequency ? BUF(a)->frequency : BUF(a)->rate; return 0; }
SFN(b_GetStatus) { struct buffer *b = BUF(a); *(uint32_t *)P(a[1]) = b->playing ? (b->looping ? 5 : 1) : 0; return 0; }
SFN(b_Lock)
{
    struct buffer *b = BUF(a);
    if (!b->smp) return 0x88780032;                         /* DSERR_INVALIDPARAM */
    uint32_t size = b->smp->size, off = (a[7] & 2) ? 0 : a[1], n = (a[7] & 2) ? size : a[2];
    if (a[7] & 1) off = ((uint32_t)b->pos * frame_bytes(b) + frame_bytes(b) * (b->rate / 50)) % size;   /* from the write cursor */
    if (off >= size || n > size) return 0x88780032;
    uint32_t first = n < size - off ? n : size - off;
    *(uint32_t *)P(a[3]) = G(b->smp->data) + off; *(uint32_t *)P(a[4]) = first;
    if (a[5]) *(uint32_t *)P(a[5]) = first < n ? G(b->smp->data) : 0;      /* wrap-around part */
    if (a[6]) *(uint32_t *)P(a[6]) = first < n ? n - first : 0;
    return 0;
}
SFN(b_Play) { struct buffer *b = BUF(a); if (b->flags & DSBCAPS_PRIMARY) return 0; b->looping = a[3] & 1; b->playing = 1; return 0; }
SFN(b_SetCurrentPosition) { BUF(a)->pos = a[1] / frame_bytes(BUF(a)); return 0; }
SFN(b_SetFormat) { set_format(BUF(a), P(a[1])); return 0; }
SFN(b_SetVolume) { BUF(a)->volume = a[1]; return 0; }
SFN(b_SetPan) { BUF(a)->pan = a[1]; return 0; }
SFN(b_SetFrequency) { BUF(a)->frequency = a[1]; return 0; }
SFN(b_Stop) { BUF(a)->playing = 0; return 0; }
/* DirectSound effects: the game uses a parametric equaliser (IDirectSoundFXParamEq) on some
 * buffers. Other effect types get the same object and are accepted without doing anything. */
SFN(fx_SetAllParameters)
{
    uint32_t *d = COM_DATA(a[0]); struct buffer *b = COM_DATA(d[0]); float p[3]; memcpy(p, P(a[1]), 12);
    if (!d[1] || d[2] >= EQ_BANDS) return 0;                                     /* not an equaliser */
    pthread_mutex_lock(&mix_lock);
    struct eq_band *e = &b->eq[d[2]];
    e->center = p[0] < 80 ? 80 : p[0] > 16000 ? 16000 : p[0]; e->bw = p[1] < 1 ? 1 : p[1] > 36 ? 36 : p[1];
    e->gain = p[2] < -15 ? -15 : p[2] > 15 ? 15 : p[2];
    b->eq_on = 0; for (int n = 0; n < EQ_BANDS; n++) b->eq_on |= b->eq[n].gain != 0;
    b->eq_rate = 0;
    if (getenv("SA_EQLOG")) LOG("DirectSound: band %u raw %.1f Hz %.1f wide %+.2f dB", d[2], p[0], p[1], p[2]);
    static int told, all = -1; if (all < 0) all = getenv("SA_EQLOG") != NULL;
    if (all || (e->gain != 0 && told++ < 4))
        LOG("DirectSound: equaliser band %u at %.0f Hz, %.0f semitones wide, %+.1f dB", d[2], e->center, e->bw, e->gain);
    pthread_mutex_unlock(&mix_lock);
    return 0;
}
SFN(fx_GetAllParameters)
{
    uint32_t *d = COM_DATA(a[0]); struct buffer *b = COM_DATA(d[0]); float p[3] = { 8000, 12, 0 };
    if (d[1] && d[2] < EQ_BANDS) { p[0] = b->eq[d[2]].center; p[1] = b->eq[d[2]].bw; p[2] = b->eq[d[2]].gain; }
    memcpy(P(a[1]), p, 12);
    return 0;
}
static const struct com_method fx_methods[] = {
    { 3, "SetAllParameters", 2, fx_SetAllParameters }, { 4, "GetAllParameters", 2, fx_GetAllParameters }, { 5, "SetPreset", 2, ok },
    { 6, "GetPreset", 2, ok }, { 7, "SetQuality", 2, ok }, { 8, "GetQuality", 2, ok },
};
SFN(b_GetObjectInPath)
{
    uint32_t obj = com_new("IDirectSoundFX", fx_methods, sizeof fx_methods / sizeof *fx_methods, 9, 12), *d = COM_DATA(obj);
    d[0] = a[0]; d[1] = *(uint32_t *)P(a[3]) == 0xc03ca9fe;   /* the buffer, and whether the equaliser interface was asked for */
    d[2] = a[2];                                               /* which of the buffer's effects */
    if (getenv("SA_EQLOG")) LOG("DirectSound: effect %u asked for on buffer %p", a[2], (void *)COM_DATA(a[0]));
    *(uint32_t *)P(a[4]) = obj;
    return 0;
}
SFN(b_SetFX)
{
    struct buffer *b = BUF(a);
    if (getenv("SA_EQLOG")) LOG("DirectSound: SetFX with %u effects on buffer %p (playing %d)", a[1], (void *)b, b->playing);
    pthread_mutex_lock(&mix_lock);                               /* a new list of effects starts flat; an empty one removes them */
    b->eq_on = 0; memset(b->eq, 0, sizeof b->eq);
    pthread_mutex_unlock(&mix_lock);
    for (uint32_t i = 0; i < a[1] && a[3]; i++) ((uint32_t *)P(a[3]))[i] = 0;                       /* DSFXR_PRESENT */
    return 0;
}
static const struct com_method buffer_methods[] = {
    { 0, "QueryInterface", 3, b_QueryInterface }, { 2, "Release", 1, b_Release },
    { 3, "GetCaps", 2, b_GetCaps }, { 4, "GetCurrentPosition", 3, b_GetCurrentPosition }, { 5, "GetFormat", 4, b_GetFormat },
    { 6, "GetVolume", 2, b_GetVolume }, { 7, "GetPan", 2, b_GetPan }, { 8, "GetFrequency", 2, b_GetFrequency },
    { 9, "GetStatus", 2, b_GetStatus }, { 10, "Initialize", 3, ok }, { 11, "Lock", 8, b_Lock }, { 12, "Play", 4, b_Play },
    { 13, "SetCurrentPosition", 2, b_SetCurrentPosition }, { 14, "SetFormat", 2, b_SetFormat }, { 15, "SetVolume", 2, b_SetVolume },
    { 16, "SetPan", 2, b_SetPan }, { 17, "SetFrequency", 2, b_SetFrequency }, { 18, "Stop", 1, b_Stop }, { 19, "Unlock", 5, ok },
    { 20, "Restore", 1, ok }, { 21, "SetFX", 4, b_SetFX }, { 22, "AcquireResources", 4, ok }, { 23, "GetObjectInPath", 5, b_GetObjectInPath },
};

static uint32_t new_buffer(uint32_t flags, uint32_t size, const uint8_t *wfx, struct sample *share)
{
    uint32_t obj = com_new("IDirectSoundBuffer8", buffer_methods, sizeof buffer_methods / sizeof *buffer_methods, 24, sizeof(struct buffer));
    struct buffer *b = COM_DATA(obj);
    b->flags = flags; b->mind = 1.0f; b->maxd = 1e9f; b->is3d = (flags & 0x10) != 0;   /* DSBCAPS_CTRL3D */
    if (wfx) set_format(b, wfx);
    if (share) { b->smp = share; share->refs++; }
    else if (size) {
        b->smp = lalloc(sizeof(struct sample) + size, 1); b->smp->refs = 1; b->smp->size = size;
        if (b->bits == 8) memset(b->smp->data, 0x80, size);           /* 8-bit PCM is unsigned: 0x80 is silence */
    }
    pthread_mutex_lock(&mix_lock);
    b->next = playing_list; if (playing_list) playing_list->prev = b; playing_list = b;
    pthread_mutex_unlock(&mix_lock);
    return obj;
}

/* ---- IDirectSound8 ------------------------------------------------------ */
SFN(ds_CreateSoundBuffer)
{
    const uint32_t *d = P(a[1]);                            /* DSBUFFERDESC: size, flags, bytes, reserved, format */
    *(uint32_t *)P(a[2]) = new_buffer(d[1], (d[1] & DSBCAPS_PRIMARY) ? 0 : d[2], d[4] ? P(d[4]) : NULL, NULL);
    return 0;
}
SFN(ds_DuplicateSoundBuffer)
{
    struct buffer *src = COM_DATA(a[1]);
    uint32_t obj = new_buffer(src->flags, 0, src->format, src->smp);
    struct buffer *b = COM_DATA(obj);
    b->volume = src->volume; b->pan = src->pan; b->frequency = src->frequency;
    *(uint32_t *)P(a[2]) = obj;
    return 0;
}
SFN(ds_GetCaps)
{
    uint32_t *c = P(a[1]);                                 /* DSCAPS, 96 bytes */
    memset(c + 1, 0, 92);
    c[1] = 0xf5f; c[2] = 100; c[3] = 192000; c[4] = 1;
    for (int i = 5; i <= 16; i++) c[i] = 64;                /* hardware mixing buffer counts */
    c[17] = c[18] = c[19] = 32u << 20;
    return 0;
}
SFN(ds_GetSpeakerConfig) { *(uint32_t *)P(a[1]) = 4; /* stereo */ return 0; }
static const struct com_method dsound_methods[] = {
    { 3, "CreateSoundBuffer", 4, ds_CreateSoundBuffer }, { 4, "GetCaps", 2, ds_GetCaps }, { 5, "DuplicateSoundBuffer", 3, ds_DuplicateSoundBuffer },
    { 6, "SetCooperativeLevel", 3, ok }, { 7, "Compact", 1, ok }, { 8, "GetSpeakerConfig", 2, ds_GetSpeakerConfig },
    { 9, "SetSpeakerConfig", 2, ok }, { 10, "Initialize", 2, ok }, { 11, "VerifyCertification", 2, get_dword_zero },
};

/* DirectSoundCreate8 and EAXDirectSoundCreate8 share this signature. */
FN(d_DirectSoundCreate8)
{
    start_output();
    *(uint32_t *)P(a[1]) = com_new("IDirectSound8", dsound_methods, sizeof dsound_methods / sizeof *dsound_methods, 12, 0);
    return 0;
}

/* ---- waveOut ----------------------------------------------------------------------------------------------------
 * The old Windows wave output interface, which sound plugins fall back to when there is no WASAPI or XAudio2. Each
 * open device is an SDL audio stream of its own beside the game's; buffers the plugin writes are queued on it, and a
 * thread of the device reports each one as done once the sound card has taken it. SA_WAVE_TRACE=1 logs what flows. */
#define WOM_OPEN 0x3bb
#define WOM_CLOSE 0x3bc
#define WOM_DONE 0x3bd
#define WHDR_DONE 1u
#define WHDR_PREPARED 2u
#define WHDR_INQUEUE 0x10u
#define WO_MAX 8
#define WO_QUEUE 256
uint64_t k_SetEvent(uint32_t *a);
static struct waveout {
    int used, closing, frame_bytes; uint32_t handle, cb_kind, cb, inst;
    SDL_AudioStream *st;
    uint32_t q[WO_QUEUE]; uint64_t q_end[WO_QUEUE]; int q_head, q_n;        /* headers still playing, and where each ends */
    uint64_t submitted;                                                    /* bytes written so far */
    pthread_t thread; int thread_done;
    uint64_t trace_bytes; float trace_peak; uint32_t trace_at;
} wo[WO_MAX];
static pthread_mutex_t wo_lock = PTHREAD_MUTEX_INITIALIZER;
static struct waveout *wo_find(uint32_t h) { for (int i = 0; i < WO_MAX; i++) if (wo[i].used && wo[i].handle == h) return &wo[i]; return NULL; }
static void wo_notify(struct waveout *w, uint32_t msg, uint32_t hdr)       /* on a thread that can run the plugin's code; lock not held */
{
    if (w->cb_kind == 0x30000 && w->cb) guest_call(w->cb, 5, w->handle, msg, w->inst, hdr, 0);
    else if (w->cb_kind == 0x50000 && w->cb && msg == WOM_DONE) { uint32_t h = w->cb; k_SetEvent(&h); }
}
/* Take the headers the device has finished with off the queue (all of them when flushing). Returns how many. */
static int wo_collect(struct waveout *w, int all, uint32_t *done, int max)
{
    int n = 0, queued = w->st ? SDL_GetAudioStreamQueued(w->st) : 0;
    uint64_t played = w->submitted - (uint64_t)(queued > 0 ? queued : 0);
    while (w->q_n && n < max && (all || w->q_end[w->q_head] <= played)) {
        uint32_t hdr = w->q[w->q_head]; uint32_t *h = P(hdr);
        h[4] = (h[4] & ~WHDR_INQUEUE) | WHDR_DONE;
        done[n++] = hdr; w->q_head = (w->q_head + 1) % WO_QUEUE; w->q_n--;
    }
    return n;
}
static void wo_thread_body(void *arg)
{
    struct waveout *w = arg; uint32_t done[32];
    for (;;) {
        pthread_mutex_lock(&wo_lock);
        int closing = w->closing, n = closing ? 0 : wo_collect(w, 0, done, 32);
        pthread_mutex_unlock(&wo_lock);
        if (closing) break;
        for (int i = 0; i < n; i++) wo_notify(w, WOM_DONE, done[i]);
        if (!n) SDL_Delay(2);
    }
    w->thread_done = 1;
}
static void *wo_thread(void *arg) { guest_thread_run(wo_thread_body, arg, 0); return NULL; }
FN(wo_Open)
{
    const uint8_t *f = P(a[2]); uint16_t tag, ch, bits; uint32_t rate;
    if (!a[2]) return 11;                                                  /* MMSYSERR_INVALPARAM */
    memcpy(&tag, f, 2); memcpy(&ch, f + 2, 2); memcpy(&rate, f + 4, 4); memcpy(&bits, f + 14, 2);
    if (tag == 0xfffe) memcpy(&tag, f + 24, 2);                            /* WAVE_FORMAT_EXTENSIBLE: the real kind starts the sub-format */
    SDL_AudioFormat fmt = tag == 3 && bits == 32 ? SDL_AUDIO_F32 : tag == 1 && bits == 16 ? SDL_AUDIO_S16 : tag == 1 && bits == 8 ? SDL_AUDIO_U8 :
                          tag == 1 && bits == 32 ? SDL_AUDIO_S32 : SDL_AUDIO_UNKNOWN;
    if (fmt == SDL_AUDIO_UNKNOWN || !ch || ch > 8 || rate < 4000 || rate > 384000) return 32;      /* WAVERR_BADFORMAT */
    if (a[5] & 1) return 0;                                                /* WAVE_FORMAT_QUERY */
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return 2;               /* MMSYSERR_BADDEVICEID */
    pthread_mutex_lock(&wo_lock);
    struct waveout *w = NULL;
    for (int i = 0; i < WO_MAX && !w; i++) if (!wo[i].used) w = &wo[i];
    if (!w) { pthread_mutex_unlock(&wo_lock); return 4; }                  /* MMSYSERR_ALLOCATED */
    memset(w, 0, sizeof *w);
    SDL_AudioSpec spec = { fmt, ch, (int)rate };
    w->st = SDL_OpenAudioDeviceStream(out_device(), &spec, NULL, NULL);
    if (!w->st) { pthread_mutex_unlock(&wo_lock); LOG("waveOut: no audio stream (%s)", SDL_GetError()); return 2; }
    SDL_ResumeAudioStreamDevice(w->st);
    w->used = 1; w->frame_bytes = ch * bits / 8; w->cb_kind = a[5] & 0x70000; w->cb = a[3]; w->inst = a[4];
    w->handle = G(lalloc(8, 1));
    pthread_attr_t at; pthread_attr_init(&at);
    if (pthread_create(&w->thread, &at, wo_thread, w)) { SDL_DestroyAudioStream(w->st); w->used = 0; pthread_mutex_unlock(&wo_lock); return 7; }
    pthread_mutex_unlock(&wo_lock);
    if (a[0]) *(uint32_t *)P(a[0]) = w->handle;
    LOG("waveOut: a plugin opened a sound output of its own, %u Hz, %u channels, %u-bit%s", rate, ch, bits, tag == 3 ? " float" : "");
    wo_notify(w, WOM_OPEN, 0);
    return 0;
}
FN(wo_PrepareHeader) { if (!wo_find(a[0])) return 5; uint32_t *h = P(a[1]); h[4] = (h[4] | WHDR_PREPARED) & ~(WHDR_DONE | WHDR_INQUEUE); return 0; }
FN(wo_UnprepareHeader) { if (!wo_find(a[0])) return 5; uint32_t *h = P(a[1]); if (h[4] & WHDR_INQUEUE) return 33; h[4] &= ~WHDR_PREPARED; return 0; }
FN(wo_Write)
{
    uint32_t *h = P(a[1]);
    pthread_mutex_lock(&wo_lock);
    struct waveout *w = wo_find(a[0]);
    if (!w || w->closing) { pthread_mutex_unlock(&wo_lock); return 5; }   /* MMSYSERR_INVALHANDLE */
    if (!(h[4] & WHDR_PREPARED)) { pthread_mutex_unlock(&wo_lock); return 34; }                     /* WAVERR_UNPREPARED */
    if ((h[4] & WHDR_INQUEUE) || w->q_n == WO_QUEUE) { pthread_mutex_unlock(&wo_lock); return 33; } /* WAVERR_STILLPLAYING */
    uint32_t len = h[1] - h[1] % (uint32_t)w->frame_bytes;
    if (len) SDL_PutAudioStreamData(w->st, P(h[0]), (int)len);
    w->submitted += len;
    h[4] = (h[4] & ~WHDR_DONE) | WHDR_INQUEUE;
    int slot = (w->q_head + w->q_n++) % WO_QUEUE; w->q[slot] = a[1]; w->q_end[slot] = w->submitted;
    static int trace = -1; if (trace < 0) trace = getenv("SA_WAVE_TRACE") != NULL;
    if (trace) {
        SDL_AudioSpec src; SDL_GetAudioStreamFormat(w->st, &src, NULL);
        const uint8_t *d = P(h[0]); float peak = w->trace_peak;
        if (src.format == SDL_AUDIO_F32) for (uint32_t i = 0; i + 4 <= len; i += 4) { float v; memcpy(&v, d + i, 4); v = fabsf(v); if (v > peak) peak = v; }
        else if (src.format == SDL_AUDIO_S16) for (uint32_t i = 0; i + 2 <= len; i += 2) { int16_t v; memcpy(&v, d + i, 2); float fv = fabsf(v / 32768.0f); if (fv > peak) peak = fv; }
        w->trace_peak = peak; w->trace_bytes += len;
        uint32_t now = (uint32_t)SDL_GetTicks();
        if (now - w->trace_at >= 5000) {
            LOG("waveOut: %.1f s of sound written in the last %.1f s, loudest sample %.4f of full scale", w->trace_bytes / (double)(w->frame_bytes * src.freq),
                (now - w->trace_at) / 1000.0, w->trace_peak);
            w->trace_at = now; w->trace_bytes = 0; w->trace_peak = 0;
        }
    }
    pthread_mutex_unlock(&wo_lock);
    return 0;
}
FN(wo_Reset)
{
    uint32_t done[WO_QUEUE]; int n;
    pthread_mutex_lock(&wo_lock);
    struct waveout *w = wo_find(a[0]);
    if (!w) { pthread_mutex_unlock(&wo_lock); return 5; }
    SDL_ClearAudioStream(w->st);
    n = wo_collect(w, 1, done, WO_QUEUE);
    pthread_mutex_unlock(&wo_lock);
    for (int i = 0; i < n; i++) wo_notify(w, WOM_DONE, done[i]);
    return 0;
}
FN(wo_Close)
{
    pthread_mutex_lock(&wo_lock);
    struct waveout *w = wo_find(a[0]);
    if (!w) { pthread_mutex_unlock(&wo_lock); return 5; }
    if (w->q_n) { pthread_mutex_unlock(&wo_lock); return 33; }
    w->closing = 1;
    pthread_mutex_unlock(&wo_lock);
    pthread_join(w->thread, NULL);
    wo_notify(w, WOM_CLOSE, 0);
    pthread_mutex_lock(&wo_lock);
    SDL_DestroyAudioStream(w->st); w->st = NULL; w->used = 0;
    pthread_mutex_unlock(&wo_lock);
    return 0;
}
FN(wo_GetNumDevs) { (void)a; return 1; }
