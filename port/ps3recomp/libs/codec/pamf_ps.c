/*
 * ps3recomp - PAMF header and MPEG program stream reader. See pamf_ps.h.
 */

#include "pamf_ps.h"
#include <stdlib.h>
#include <string.h>

static u32 rd16(const u8* p) { return ((u32)p[0] << 8) | p[1]; }
static u32 rd32(const u8* p) { return (rd16(p) << 16) | rd16(p + 2); }

int pamf_parse_header(const u8* h, u32 avail, PamfHeaderInfo* out)
{
    memset(out, 0, sizeof(*out));
    if (avail < PAMF_HDR_STREAMS || memcmp(h, "PAMF", 4))
        return -1;
    if (memcmp(h + PAMF_HDR_VERSION, "0040", 4) && memcmp(h + PAMF_HDR_VERSION, "0041", 4))
        return -2;
    out->header_size = rd32(h + PAMF_HDR_HEADER_SIZE) * 2048u;
    out->data_size   = (u64)rd32(h + PAMF_HDR_DATA_SIZE) * 2048u;
    out->start_pts   = ((u64)rd16(h + PAMF_HDR_START_PTS) << 32) | rd32(h + PAMF_HDR_START_PTS + 2);
    out->end_pts     = ((u64)rd16(h + PAMF_HDR_END_PTS) << 32) | rd32(h + PAMF_HDR_END_PTS + 2);
    out->mux_rate    = rd32(h + PAMF_HDR_MUX_RATE);
    out->num_streams = h[PAMF_HDR_NUM_STREAMS];
    if (!out->header_size ||
        PAMF_HDR_STREAMS + out->num_streams * PAMF_STREAM_SIZE > avail)
        return -3;
    return 0;
}

/* ------------------------------------------------------------------------- */

typedef struct { u8* p; u32 len, cap; } Buf;

static int buf_add(Buf* b, const u8* d, u32 n)
{
    if (b->len + n > b->cap) {
        u32 cap = b->cap ? b->cap : 65536;
        while (cap < b->len + n) cap *= 2;
        u8* p = (u8*)realloc(b->p, cap);
        if (!p) return 0;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    return 1;
}

static void buf_drop(Buf* b, u32 n)
{
    memmove(b->p, b->p + n, b->len - n);
    b->len -= n;
}

/* A PTS belongs to the first unit that starts at or after `at`. */
#define MARKS 64
typedef struct {
    Buf b;
    u64 base;                 /* stream offset of b.p[0] */
    struct { u64 at; u32 pts; } mark[MARKS];
    u32 nmark;
} Es;

struct PamfDemux {
    u8  vcoding, vid, asub;
    int has_audio;
    pamf_au_fn fn;
    void* ctx;
    Buf ps;
    Es  v, a;
    u32 vscan;                /* next byte of v.b to look at */
    int vstarted, vpicture;   /* a unit is open / it has picture data */
    u32 vpts;
};

static void es_mark(Es* e, u32 pts)
{
    if (e->nmark == MARKS) {   /* only a broken stream gets here */
        memmove(e->mark, e->mark + 1, sizeof(e->mark) - sizeof(e->mark[0]));
        e->nmark--;
    }
    e->mark[e->nmark].at = e->base + e->b.len;
    e->mark[e->nmark++].pts = pts;
}

static u32 es_pts_at(Es* e, u64 at)
{
    u32 n = 0, pts = PAMF_NO_PTS;
    while (n < e->nmark && e->mark[n].at <= at)
        pts = e->mark[n++].pts;
    if (n) {
        memmove(e->mark, e->mark + n, (e->nmark - n) * sizeof(e->mark[0]));
        e->nmark -= n;
    }
    return pts;
}

static void es_drop(Es* e, u32 n) { buf_drop(&e->b, n); e->base += n; }

/* Does the start code at p begin a new access unit, given that the open one
 * already has picture data? Sets *pic when it is picture data itself. p has at
 * least 5 bytes. */
static int starts_unit(u8 coding, const u8* p, int* pic)
{
    const u8 c = p[3];
    *pic = 0;
    if (coding == PAMF_CODING_AVC) {
        const u8 t = c & 0x1F;
        if (t == 1 || t == 5) {
            *pic = 1;
            return (p[4] & 0x80) != 0;       /* first_mb_in_slice == 0 */
        }
        return t == 9 || t == 7 || t == 8 || t == 6;
    }
    if (c == 0x00) { *pic = 1; return 1; }   /* picture_start_code */
    return c == 0xB3 || c == 0xB8;           /* sequence header, GOP */
}

static void video_scan(PamfDemux* d)
{
    Es* e = &d->v;
    u32 start = 0;                           /* of the open unit in e->b */
    u32 i = d->vscan;
    while (i + 5 <= e->b.len) {
        const u8* p = e->b.p + i;
        if (p[2] > 1) { i += 3; continue; }
        if (p[0] || p[1] || p[2] != 1) { i++; continue; }
        int pic;
        const int begins = starts_unit(d->vcoding, p, &pic);
        if (begins && (!d->vstarted || d->vpicture)) {
            /* H.264 start codes may have a leading zero; it stays with the
             * unit before, where it is legal trailing data. */
            if (d->vstarted)
                d->fn(d->ctx, PAMF_AU_VIDEO, e->b.p + start, i - start, d->vpts);
            start = i;
            d->vstarted = 1;
            d->vpicture = 0;
            d->vpts = es_pts_at(e, e->base + i);
        }
        if (pic) d->vpicture = 1;
        i += 4;
    }
    d->vscan = i;
    if (start) {
        es_drop(e, start);
        d->vscan -= start;
    }
}

static void audio_scan(PamfDemux* d)
{
    Es* e = &d->a;
    u32 i = 0;
    while (i + 8 <= e->b.len) {
        const u8* p = e->b.p + i;
        if (p[0] != 0x0F || p[1] != 0xD0) { i++; continue; }
        const u32 n = ((((u32)p[2] & 3) << 8 | p[3]) + 1) * 8;
        if (i + 8 + n > e->b.len) break;
        d->fn(d->ctx, PAMF_AU_AUDIO, p + 8, n, es_pts_at(e, e->base + i));
        i += 8 + n;
    }
    if (i) es_drop(e, i);
}

static void pes(PamfDemux* d, u8 id, const u8* p, u32 len)
{
    if (len < 3 || (p[0] & 0xC0) != 0x80 || 3u + p[2] > len) return;
    u32 pts = PAMF_NO_PTS;
    if ((p[1] & 0x80) && p[2] >= 5)
        pts = ((u32)(p[3] >> 1 & 7) << 30) | ((u32)p[4] << 22) | ((u32)(p[5] >> 1) << 15) |
              ((u32)p[6] << 7) | (p[7] >> 1);
    const u8* q = p + 3 + p[2];
    u32 n = len - 3 - p[2];

    if (id == 0xBD) {
        if (n < 4 || !d->has_audio || q[0] != d->asub) return;
        if (pts != PAMF_NO_PTS) es_mark(&d->a, pts);
        if (buf_add(&d->a.b, q + 4, n - 4)) audio_scan(d);
    } else if (d->vcoding && id == d->vid) {
        if (pts != PAMF_NO_PTS) es_mark(&d->v, pts);
        if (buf_add(&d->v.b, q, n)) video_scan(d);
    }
}

void pamf_demux_push(PamfDemux* d, const u8* data, u32 size)
{
    if (!buf_add(&d->ps, data, size)) return;
    u32 i = 0;
    const u32 len = d->ps.len;
    while (i + 14 <= len) {
        const u8* p = d->ps.p + i;
        if (p[0] || p[1] || p[2] != 1 || p[3] < 0xB9) { i++; continue; }
        if (p[3] == 0xB9) { i += 4; continue; }
        if (p[3] == 0xBA) {
            const u32 n = 14 + (p[13] & 7);
            if (i + n > len) break;
            i += n;
            continue;
        }
        const u32 n = 6 + rd16(p + 4);
        if (i + n > len) break;
        pes(d, p[3], p + 6, n - 6);
        i += n;
    }
    buf_drop(&d->ps, i);
}

void pamf_demux_flush(PamfDemux* d)
{
    if (d->vstarted && d->vpicture)
        d->fn(d->ctx, PAMF_AU_VIDEO, d->v.b.p, d->v.b.len, d->vpts);
    pamf_demux_reset(d);
}

void pamf_demux_reset(PamfDemux* d)
{
    d->ps.len = d->v.b.len = d->a.b.len = 0;
    d->v.nmark = d->a.nmark = 0;
    d->vscan = 0;
    d->vstarted = d->vpicture = 0;
}

PamfDemux* pamf_demux_open(u8 video_coding, u8 video_id,
                           int has_audio, u8 audio_sub_id,
                           pamf_au_fn fn, void* ctx)
{
    PamfDemux* d = (PamfDemux*)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->vcoding = video_coding;
    d->vid = video_id;
    d->has_audio = has_audio;
    d->asub = audio_sub_id;
    d->fn = fn;
    d->ctx = ctx;
    return d;
}

void pamf_demux_close(PamfDemux* d)
{
    if (!d) return;
    free(d->ps.p);
    free(d->v.b.p);
    free(d->a.b.p);
    free(d);
}