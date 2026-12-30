/*
 * ps3recomp - cellSail's playback engine. See sail_media.h.
 */

#include "sail_media.h"
#include "pamf_ps.h"
#include "vdec_ffmpeg.h"
#include "cellVdec.h"
#include "../../third_party/at3_standalone/at3_bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
typedef CRITICAL_SECTION   Mtx;
typedef CONDITION_VARIABLE Cnd;
#define mtx_init(m)       InitializeCriticalSection(m)
#define mtx_lock(m)       EnterCriticalSection(m)
#define mtx_unlock(m)     LeaveCriticalSection(m)
#define cnd_init(c)       InitializeConditionVariable(c)
#define cnd_all(c)        WakeAllConditionVariable(c)
#define cnd_wait_ms(c, m, ms) SleepConditionVariableCS(c, m, ms)
static u64 now_ticks(void)   /* 90 kHz */
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (u64)(t.QuadPart / f.QuadPart) * 90000u +
           (u64)(t.QuadPart % f.QuadPart) * 90000u / (u64)f.QuadPart;
}
static u64 self_id(void) { return GetCurrentThreadId(); }
#else
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t Mtx;
typedef pthread_cond_t  Cnd;
#define mtx_init(m)       pthread_mutex_init(m, NULL)
#define mtx_lock(m)       pthread_mutex_lock(m)
#define mtx_unlock(m)     pthread_mutex_unlock(m)
#define cnd_init(c)       pthread_cond_init(c, NULL)
#define cnd_all(c)        pthread_cond_broadcast(c)
static void cnd_wait_ms(Cnd* c, Mtx* m, u32 ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000L;
    t.tv_nsec %= 1000000000L;
    pthread_cond_timedwait(c, m, &t);
}
static u64 now_ticks(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 90000u + (u64)t.tv_nsec * 9u / 100000u;
}
static u64 self_id(void) { return (u64)(uintptr_t)pthread_self(); }
#endif

#define AUDIO_RATE   48000u
#define READ_BYTES   65536u
#define MAX_CH       2u

/* The worker reads on until both queues have their minimum, or one is full:
 * the two streams are interleaved unevenly, so one bound alone would starve
 * the other. A 720p picture is 1.4 MB. */
#define PIC_CAP      40u
#define PIC_MIN      6u
#define PCM_CAP      (AUDIO_RATE * 4u)
#define PCM_MIN      (AUDIO_RATE / 2u)

/* The movie follows the audio the title pulls. After this long without a pull
 * it follows the wall clock instead. */
#define AUDIO_GONE   45000u              /* 0.5 s in 90 kHz */

typedef struct { u8* yuv; u32 w, h, pts, ticks; } Pic;

struct SailMedia {
    SailMediaIo io;
    void* ctx;
    Mtx mtx;
    Cnd cnd;
    u64 worker;

    /* What the title asked for, under mtx. */
    enum { CMD_NONE, CMD_OPEN, CMD_CLOSE, CMD_REWIND } cmd;
    u32 cmd_source;
    int cmd_result;
    int opened, playing, paused, eof;

    /* From the header. */
    PamfHeaderInfo hdr;
    u8  vcoding, vid, asub;
    u32 width, height, channels;

    /* Worker only. */
    int file_open;
    u64 pos, end;
    PamfDemux* demux;
    VdecFf* vdec;
    void* adec;
    int abytes;
    u8* rbuf;
    float *left, *right;

    /* Queues, under mtx. */
    Pic pic[PIC_CAP];
    u32 pic_r, pic_n;
    float* pcm;               /* PCM_CAP frames of MAX_CH, a ring */
    u32 pcm_r, pcm_n;
    u32 pcm_pts;              /* time of the frame at pcm_r */
    int pcm_timed;            /* pcm_pts is known */
    u32 pcm_sub;              /* samples past pcm_pts (less than one tick) */

    /* Clock, under mtx: movie time base at host time base_at. */
    u32 base;
    u64 base_at;
    int clock_on;
    u64 pulled_at;            /* last audio pull; 0 = never */
    int heard;                /* sound has been handed out since the start */
    int shown;                /* so has a picture */
    u32 shown_pts;
    u32 last_pts, last_ticks; /* newest picture queued */
};

/* ---- clock (mtx held) ---- */

static u32 clock_now(SailMedia* m)
{
    if (!m->clock_on || m->paused) return m->base;
    u64 d = now_ticks() - m->base_at;
    /* Between two pulls the time runs on, but not past the next one. */
    if (m->pulled_at && now_ticks() - m->pulled_at < AUDIO_GONE && d > 4500)
        d = 4500;
    return m->base + (u32)d;
}

static void clock_set(SailMedia* m, u32 t)
{
    m->base = t;
    m->base_at = now_ticks();
    m->clock_on = 1;
}

/* ---- queues ---- */

static void queues_clear(SailMedia* m)      /* mtx held */
{
    while (m->pic_n) {
        free(m->pic[m->pic_r].yuv);
        m->pic_r = (m->pic_r + 1) % PIC_CAP;
        m->pic_n--;
    }
    m->pcm_n = 0;
    m->pcm_timed = 0;
    m->pcm_sub = 0;
    m->clock_on = 0;
    m->pulled_at = 0;
    m->heard = 0;
    m->shown = 0;
    m->base = (u32)m->hdr.start_pts;
    m->last_pts = m->last_ticks = 0;
}

static void pcm_skip(SailMedia* m, u32 n)   /* mtx held; n <= pcm_n */
{
    m->pcm_r = (m->pcm_r + n) % PCM_CAP;
    m->pcm_n -= n;
    m->pcm_sub += n;                        /* 48 kHz to 90 kHz is 8:15 */
    m->pcm_pts += m->pcm_sub / 8 * 15;
    m->pcm_sub %= 8;
}

static void on_picture(void* ctx, const VdecFfPicture* p)
{
    SailMedia* m = (SailMedia*)ctx;
    mtx_lock(&m->mtx);
    if (m->pic_n == PIC_CAP) {              /* a unit can hold more than one */
        free(m->pic[m->pic_r].yuv);
        m->pic_r = (m->pic_r + 1) % PIC_CAP;
        m->pic_n--;
    }
    Pic* q = &m->pic[(m->pic_r + m->pic_n++) % PIC_CAP];
    q->yuv = p->yuv;
    q->w = p->width;
    q->h = p->height;
    q->ticks = p->frame_ticks ? p->frame_ticks : 3003;
    /* Not every unit has a time of its own. Pictures come out in display
     * order, so such a one follows the picture before it. */
    q->pts = p->token != PAMF_NO_PTS ? p->token
           : m->last_ticks ? m->last_pts + m->last_ticks : (u32)m->hdr.start_pts;
    m->last_pts = q->pts;
    m->last_ticks = q->ticks;
    mtx_unlock(&m->mtx);
}

static void on_audio(SailMedia* m, const u8* au, u32 size, u32 pts)
{
    if (!m->adec) {
        m->abytes = (int)size;
        m->adec = at3p_open((int)m->channels, &m->abytes);
        if (!m->adec) return;
    }
    int n = 0;
    if (at3p_decode(m->adec, m->left, m->right, &n, au, (int)size) < 0 || n <= 0)
        return;
    mtx_lock(&m->mtx);
    if (!m->pcm_timed && pts != PAMF_NO_PTS) {
        m->pcm_pts = pts;
        m->pcm_timed = 1;
        m->pcm_sub = 0;
    }
    if (m->pcm_n + (u32)n > PCM_CAP)        /* nobody listens: keep the newest */
        pcm_skip(m, m->pcm_n + (u32)n - PCM_CAP);
    for (int i = 0; i < n; i++) {
        float* d = m->pcm + (m->pcm_r + m->pcm_n + (u32)i) % PCM_CAP * MAX_CH;
        d[0] = m->left[i];
        d[1] = m->channels > 1 ? m->right[i] : m->left[i];
    }
    m->pcm_n += (u32)n;
    mtx_unlock(&m->mtx);
}

static void on_au(void* ctx, int kind, const u8* au, u32 size, u32 pts)
{
    SailMedia* m = (SailMedia*)ctx;
    if (kind == PAMF_AU_AUDIO) {
        on_audio(m, au, size, pts);
        return;
    }
    if (!m->vdec) return;
    vdec_ff_decode(m->vdec, au, size, pts, on_picture, m);
}

/* ---- worker ---- */

static void worker_rewind(SailMedia* m)
{
    m->pos = m->hdr.header_size;
    if (m->demux) pamf_demux_reset(m->demux);
    if (m->vdec) vdec_ff_reset(m->vdec);
    if (m->adec) at3p_flush(m->adec);
}

static void worker_close(SailMedia* m)
{
    if (m->file_open) m->io.close(m->ctx);
    m->file_open = 0;
    pamf_demux_close(m->demux);
    m->demux = NULL;
    if (m->vdec) vdec_ff_close(m->vdec);
    m->vdec = NULL;
    if (m->adec) at3p_close(m->adec);
    m->adec = NULL;
}

static int worker_open(SailMedia* m, u32 source)
{
    worker_close(m);
    if (m->vcoding) {
        m->vdec = vdec_ff_open(m->vcoding == PAMF_CODING_AVC ? CELL_VDEC_CODEC_TYPE_AVC
                                                             : CELL_VDEC_CODEC_TYPE_MPEG2);
        if (!m->vdec) return -2;
    }
    m->demux = pamf_demux_open(m->vcoding, m->vid, m->channels != 0, m->asub, on_au, m);
    if (!m->demux) return -3;
    if (m->io.open(m->ctx, source)) return -4;
    m->file_open = 1;
    m->end = m->hdr.header_size + m->hdr.data_size;
    worker_rewind(m);
    return 0;
}

/* Read and decode one block. Returns 1 at the end of the movie. */
static int worker_step(SailMedia* m)
{
    u32 n = READ_BYTES;
    if (m->pos + n > m->end) n = (u32)(m->end - m->pos);
    const int got = n ? m->io.read(m->ctx, m->pos, m->rbuf, n) : 0;
    if (got <= 0) {
        if (got < 0)
            printf("[cellSail] read error %d at 0x%llX: movie ends here\n", got,
                   (unsigned long long)m->pos);
        pamf_demux_flush(m->demux);
        if (m->vdec) vdec_ff_drain(m->vdec, on_picture, m);
        return 1;
    }
    m->pos += (u32)got;
    pamf_demux_push(m->demux, m->rbuf, (u32)got);
    return 0;
}

static int want_more(SailMedia* m)          /* mtx held */
{
    if (m->pic_n >= PIC_CAP - 4) return 0;
    const int audio_on = m->pulled_at && now_ticks() - m->pulled_at < AUDIO_GONE;
    if (m->channels && audio_on && m->pcm_n >= PCM_CAP - READ_BYTES) return 0;
    return (m->vcoding && m->pic_n < PIC_MIN) ||
           (m->channels && m->pcm_n < PCM_MIN && (audio_on || !m->vcoding));
}

/* Everything decoded has been shown and heard. */
static int played_out(SailMedia* m)         /* mtx held */
{
    if (!m->eof || m->paused) return 0;
    const u32 t = clock_now(m);
    if (m->pic_n) return 0;
    if (m->last_ticks && (s32)(t - (m->last_pts + m->last_ticks)) < 0) return 0;
    const int audio_on = m->pulled_at && now_ticks() - m->pulled_at < AUDIO_GONE;
    if (audio_on) return m->pcm_n == 0;
    return !m->pcm_timed || (s32)(t - (m->pcm_pts + m->pcm_n / 8 * 15)) >= 0;
}

static void worker_loop(SailMedia* m)
{
    mtx_lock(&m->mtx);
    m->worker = self_id();
    cnd_all(&m->cnd);
    for (;;) {
        if (m->cmd != CMD_NONE) {
            const int cmd = m->cmd;
            const u32 source = m->cmd_source;
            mtx_unlock(&m->mtx);
            int rc = 0;
            if (cmd == CMD_OPEN) {
                rc = worker_open(m, source);
                if (rc) worker_close(m);
            } else if (cmd == CMD_CLOSE) {
                worker_close(m);
            } else {
                worker_rewind(m);
            }
            mtx_lock(&m->mtx);
            queues_clear(m);
            m->eof = 0;
            m->opened = cmd == CMD_CLOSE ? 0 : cmd == CMD_OPEN ? rc == 0 : m->opened;
            m->cmd_result = rc;
            m->cmd = CMD_NONE;
            cnd_all(&m->cnd);
            continue;
        }
        if (m->opened && !m->eof && want_more(m)) {
            mtx_unlock(&m->mtx);
            const int end = worker_step(m);
            mtx_lock(&m->mtx);
            if (end) m->eof = 1;
            continue;
        }
        if (m->opened && m->playing && played_out(m)) {
            m->playing = 0;
            mtx_unlock(&m->mtx);
            const int go_on = m->io.ended(m->ctx);
            mtx_lock(&m->mtx);
            /* Back to the start either way: the title may start it again
             * later, or has done so while ended() ran. A command that came in
             * meanwhile wins. */
            if (m->cmd == CMD_NONE && m->opened) {
                mtx_unlock(&m->mtx);
                worker_rewind(m);
                mtx_lock(&m->mtx);
                queues_clear(m);
                m->eof = 0;
                if (go_on) m->playing = 1;
            }
            continue;
        }
        cnd_wait_ms(&m->cnd, &m->mtx, m->opened ? 5 : 1000);
    }
}

#ifdef _WIN32
static unsigned __stdcall worker_main(void* p) { worker_loop((SailMedia*)p); return 0; }
#else
static void* worker_main(void* p) { worker_loop((SailMedia*)p); return NULL; }
#endif

/* ---- the interface ---- */

SailMedia* sail_media_create(const SailMediaIo* io, void* ctx)
{
    SailMedia* m = (SailMedia*)calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->io = *io;
    m->ctx = ctx;
    m->rbuf  = (u8*)malloc(READ_BYTES);
    m->left  = (float*)malloc(8192 * sizeof(float));
    m->right = (float*)malloc(8192 * sizeof(float));
    m->pcm   = (float*)malloc(PCM_CAP * MAX_CH * sizeof(float));
    int ok = m->rbuf && m->left && m->right && m->pcm;
    mtx_init(&m->mtx);
    cnd_init(&m->cnd);
    if (ok) {
#ifdef _WIN32
        HANDLE t = (HANDLE)_beginthreadex(NULL, 8u << 20, worker_main, m, 0, NULL);
        ok = t != 0;
        if (t) CloseHandle(t);
#else
        pthread_t t;
        ok = pthread_create(&t, NULL, worker_main, m) == 0;
        if (ok) pthread_detach(t);
#endif
    }
    if (!ok) {
        free(m->rbuf); free(m->left); free(m->right); free(m->pcm);
        free(m);
        return NULL;
    }
    return m;
}

/* Hand the worker a command, and wait until it is done if `wait`. Stop and
 * close do not wait: the worker may be inside io.ended(), in a callback of the
 * title that needs a lock the caller of stop is holding. */
static int command(SailMedia* m, int cmd, u32 source, int wait)   /* mtx held */
{
    m->playing = 0;
    if (!wait) {
        queues_clear(m);
        if (m->cmd != CMD_CLOSE) m->cmd = cmd;      /* close includes a rewind */
        cnd_all(&m->cnd);
        return 0;
    }
    while (m->cmd != CMD_NONE) cnd_wait_ms(&m->cnd, &m->mtx, 100);
    m->cmd_source = source;
    m->cmd = cmd;
    cnd_all(&m->cnd);
    while (m->cmd != CMD_NONE) cnd_wait_ms(&m->cnd, &m->mtx, 100);
    return m->cmd_result;
}

int sail_media_open(SailMedia* m, u32 source, const u8* header)
{
    PamfHeaderInfo h;
    if (pamf_parse_header(header, 2048, &h)) return -1;
    u8 vcoding = 0, vid = 0, asub = 0;
    u32 w = 0, hgt = 0, ch = 0;
    for (u32 i = 0; i < h.num_streams; i++) {
        const u8* s = header + PAMF_HDR_STREAMS + i * PAMF_STREAM_SIZE;
        if (!vcoding && (s[0] == PAMF_CODING_AVC || s[0] == PAMF_CODING_M2V)) {
            vcoding = s[0];
            vid = s[4];
            w = s[0x19] * 16u;
            hgt = s[0x1B] * 16u;
        } else if (!ch && s[0] == PAMF_CODING_ATRAC3P) {
            asub = s[5];
            ch = s[0x12] & 0x0F;
        } else {
            printf("[cellSail] stream %u (coding 0x%02X) is not played\n", i, s[0]);
        }
    }
    if (ch > MAX_CH) {
        printf("[cellSail] %u audio channels: played without sound\n", ch);
        ch = 0;
    }
    if (!vcoding && !ch) return -1;

    mtx_lock(&m->mtx);
    const int on_worker = m->worker == self_id();    /* from io.ended() */
    if (!on_worker)
        command(m, CMD_CLOSE, 0, 1);                 /* nothing uses the fields below now */
    m->hdr = h;
    m->vcoding = vcoding;
    m->vid = vid;
    m->asub = asub;
    m->width = w;
    m->height = hgt;
    m->channels = ch;
    int rc;
    if (on_worker) {
        mtx_unlock(&m->mtx);
        rc = worker_open(m, source);
        if (rc) worker_close(m);
        mtx_lock(&m->mtx);
        queues_clear(m);
        m->eof = 0;
        m->opened = rc == 0;
    } else {
        rc = command(m, CMD_OPEN, source, 1);
    }
    mtx_unlock(&m->mtx);
    return rc;
}

void sail_media_play(SailMedia* m, int paused)
{
    mtx_lock(&m->mtx);
    if (m->opened) {
        m->playing = 1;
        m->paused = paused;
        m->clock_on = 0;
        cnd_all(&m->cnd);
    }
    mtx_unlock(&m->mtx);
}

void sail_media_pause(SailMedia* m, int paused)
{
    mtx_lock(&m->mtx);
    if (m->clock_on) {
        if (paused && !m->paused) m->base = clock_now(m);
        else if (!paused && m->paused) m->base_at = now_ticks();
    }
    m->paused = paused;
    mtx_unlock(&m->mtx);
}

void sail_media_stop(SailMedia* m)
{
    mtx_lock(&m->mtx);
    if (m->worker == self_id()) m->playing = 0;      /* ended() rewinds or not */
    else if (m->opened) command(m, CMD_REWIND, 0, 0);
    mtx_unlock(&m->mtx);
}

void sail_media_close(SailMedia* m, int wait)
{
    mtx_lock(&m->mtx);
    if (m->worker != self_id()) command(m, CMD_CLOSE, 0, wait);
    mtx_unlock(&m->mtx);
}

void sail_media_info(SailMedia* m, u32* width, u32* height, u32* channels)
{
    mtx_lock(&m->mtx);
    if (width) *width = m->width;
    if (height) *height = m->height;
    if (channels) *channels = m->channels;
    mtx_unlock(&m->mtx);
}

u8* sail_media_picture(SailMedia* m, u32* width, u32* height, u32* pts)
{
    u8* yuv = NULL;
    mtx_lock(&m->mtx);
    if (m->playing && m->cmd == CMD_NONE) {
        /* A silent movie, or one whose sound nobody pulls, starts its clock
         * with its first picture. */
        if (!m->clock_on && m->pic_n && !m->paused)
            clock_set(m, m->shown ? m->shown_pts : m->pic[m->pic_r].pts);
        /* Started paused: the first picture comes out all the same, and only
         * that one. Titles wait for it before they let the movie run. */
        const int still = m->paused && !m->shown;
        const u32 t = clock_now(m);
        while (m->pic_n && (still ? !yuv : m->clock_on && (s32)(t - m->pic[m->pic_r].pts) >= 0)) {
            Pic* p = &m->pic[m->pic_r];
            free(yuv);                               /* late: skip the older one */
            yuv = p->yuv;
            *width = p->w;
            *height = p->h;
            *pts = p->pts;
            m->shown = 1;
            m->shown_pts = p->pts;
            m->pic_r = (m->pic_r + 1) % PIC_CAP;
            m->pic_n--;
        }
        if (yuv) cnd_all(&m->cnd);
    }
    mtx_unlock(&m->mtx);
    return yuv;
}

int sail_media_audio(SailMedia* m, float* out, u32 samples, u32* pts)
{
    int ok = 0;
    mtx_lock(&m->mtx);
    if (m->playing && m->cmd == CMD_NONE && !m->paused && m->channels) {
        const u32 ch = m->channels;
        m->pulled_at = now_ticks();
        if (!m->heard && m->clock_on && m->pcm_timed) {
            /* The picture clock is already running: join it. */
            const s32 behind = (s32)(clock_now(m) - m->pcm_pts);
            if (behind > 0) {
                u32 n = (u32)behind / 15 * 8;
                pcm_skip(m, n < m->pcm_n ? n : m->pcm_n);
            }
        }
        if (m->pcm_n || m->eof) {
            const u32 n = samples < m->pcm_n ? samples : m->pcm_n;
            const u32 t = m->pcm_n ? m->pcm_pts : clock_now(m);
            for (u32 i = 0; i < n; i++) {
                const float* s = m->pcm + (m->pcm_r + i) % PCM_CAP * MAX_CH;
                for (u32 c = 0; c < ch; c++) out[i * ch + c] = s[c];
            }
            memset(out + n * ch, 0, (samples - n) * ch * sizeof(float));
            if (n) { pcm_skip(m, n); m->heard = 1; }
            clock_set(m, t);
            *pts = t;
            ok = 1;
        }
        cnd_all(&m->cnd);
        /* Nothing decoded yet: no sound, and the movie waits for it. */
    }
    mtx_unlock(&m->mtx);
    return ok;
}
