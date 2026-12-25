/* vorbisfile.dll: forwarded to the host's libvorbisfile. The game owns a
 * 32-bit OggVorbis_File structure; we keep the real 64-bit decoder state on
 * the host side, keyed by the game's pointer, and call back into the game
 * for file access. These functions use the C calling convention. */
#include "loader.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <vorbis/vorbisfile.h>

#define FN(name) uint64_t name(uint32_t *a)
struct stream { uint32_t guest_vf, datasource, read, seek, close, tell, info32; OggVorbis_File vf; struct stream *next; };
static struct stream *streams;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static struct stream *find(uint32_t guest_vf)
{
    pthread_mutex_lock(&lock);
    struct stream *s = streams;
    while (s && s->guest_vf != guest_vf) s = s->next;
    pthread_mutex_unlock(&lock);
    return s;
}

static size_t cb_read(void *ptr, size_t size, size_t nmemb, void *ds)
{
    struct stream *s = ds;
    size_t want = size * nmemb, done = 0;
    char *low = lalloc(want ? want : 1, 0);                 /* the game can only write below 4 GiB */
    if (want) done = (uint32_t)guest_call(s->read, 4, G(low), 1u, (uint32_t)want, s->datasource);
    if (done > want) done = 0;
    memcpy(ptr, low, done);
    lfree(low);
    return size ? done / size : 0;
}
static int cb_seek(void *ds, ogg_int64_t off, int whence)
{
    struct stream *s = ds;
    return s->seek ? (int)guest_call(s->seek, 4, s->datasource, (uint32_t)off, (uint32_t)((uint64_t)off >> 32), (uint32_t)whence) : -1;
}
static int cb_close(void *ds) { struct stream *s = ds; return s->close ? (int)guest_call(s->close, 1, s->datasource) : 0; }
static long cb_tell(void *ds) { struct stream *s = ds; return s->tell ? (long)(int32_t)guest_call(s->tell, 1, s->datasource) : -1; }

/* int ov_open_callbacks(void *datasource, OggVorbis_File *vf, char *initial, long ibytes, ov_callbacks callbacks) */
FN(v_ov_open_callbacks)
{
    struct stream *s = calloc(1, sizeof *s);
    s->guest_vf = a[1]; s->datasource = a[0]; s->read = a[4]; s->seek = a[5]; s->close = a[6]; s->tell = a[7];
    ov_callbacks cb = { cb_read, s->seek ? cb_seek : NULL, cb_close, s->tell ? cb_tell : NULL };
    int r = ov_open_callbacks(s, &s->vf, a[2] ? P(a[2]) : NULL, (long)(int32_t)a[3], cb);
    if (r < 0) { free(s); return (uint32_t)r; }
    pthread_mutex_lock(&lock);
    s->next = streams; streams = s;
    pthread_mutex_unlock(&lock);
    return 0;
}
FN(v_ov_clear)
{
    pthread_mutex_lock(&lock);
    struct stream **pp = &streams, *s = NULL;
    while (*pp && (*pp)->guest_vf != a[0]) pp = &(*pp)->next;
    if (*pp) { s = *pp; *pp = s->next; }
    pthread_mutex_unlock(&lock);
    if (!s) return 0;
    ov_clear(&s->vf);
    if (s->info32) lfree(P(s->info32));
    free(s);
    return 0;
}
/* vorbis_info *ov_info(vf, link): returns a 32-bit layout copy */
FN(v_ov_info)
{
    struct stream *s = find(a[0]);
    vorbis_info *vi = s ? ov_info(&s->vf, (int)a[1]) : NULL;
    if (!vi) return 0;
    if (!s->info32) s->info32 = G(lalloc(32, 1));
    int32_t *o = P(s->info32);
    o[0] = vi->version; o[1] = vi->channels; o[2] = (int32_t)vi->rate; o[3] = (int32_t)vi->bitrate_upper;
    o[4] = (int32_t)vi->bitrate_nominal; o[5] = (int32_t)vi->bitrate_lower; o[6] = (int32_t)vi->bitrate_window;
    return s->info32;
}
FN(v_ov_time_total) { struct stream *s = find(a[0]); return_double(s ? ov_time_total(&s->vf, (int)a[1]) : -131.0); return 0; }
FN(v_ov_time_tell) { struct stream *s = find(a[0]); return_double(s ? ov_time_tell(&s->vf) : -131.0); return 0; }
FN(v_ov_time_seek)
{
    struct stream *s = find(a[0]); double t;
    memcpy(&t, &a[1], 8);
    return s ? (uint32_t)ov_time_seek(&s->vf, t) : (uint32_t)-131;
}
/* long ov_read(vf, buffer, length, bigendianp, word, sgned, int *bitstream) */
FN(v_ov_read)
{
    struct stream *s = find(a[0]); int section = 0;
    if (!s) return (uint32_t)-131;
    long r = ov_read(&s->vf, P(a[1]), (int)a[2], (int)a[3], (int)a[4], (int)a[5], &section);
    if (a[6]) *(int32_t *)P(a[6]) = section;
    return (uint32_t)r;
}
