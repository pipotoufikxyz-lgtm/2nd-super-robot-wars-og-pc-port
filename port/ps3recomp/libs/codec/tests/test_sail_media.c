/*
 * test_sail_media - cellSail's playback engine on a PAMF file.
 *
 *   test_sail_media decode FILE OUT.yuv OUT.f32   every picture (I420) and all
 *                                                 sound (interleaved float), as
 *                                                 fast as it goes; prints a
 *                                                 picture count and the times
 *   test_sail_media play FILE SECONDS [mute]      in real time, sound pulled in
 *                                                 256-frame blocks as a mixer
 *                                                 does; checks order, rate, the
 *                                                 picture/sound distance, pause,
 *                                                 stop and restart
 *   test_sail_media end FILE LOOPS                to the end, repeated LOOPS times
 */
#include "../sail_media.c"

/* What a host without a game has to supply. */
uint8_t* vm_base;
const void* function_table;
unsigned function_table_count;

static int fails;
#define CHECK(c, ...) do { printf((c) ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); \
                           printf("\n"); fflush(stdout); if (!(c)) fails++; } while (0)

#ifdef _WIN32
#define sleep_ms(n) Sleep(n)
#define seek64 _fseeki64
#else
#include <unistd.h>
#define sleep_ms(n) usleep((n) * 1000)
#define seek64 fseeko
#endif

static const char* s_path;
static FILE* s_file;
static int s_opens, s_closes, s_ended, s_loops;

static int f_open(void* io, u32 src) { (void)io; (void)src; s_opens++; s_file = fopen(s_path, "rb"); return s_file ? 0 : -1; }
static int f_read(void* io, u64 off, void* d, u32 n)
{
    (void)io;
    if (seek64(s_file, (long long)off, SEEK_SET)) return -1;
    return (int)fread(d, 1, n, s_file);
}
static void f_close(void* io) { (void)io; s_closes++; fclose(s_file); s_file = NULL; }
static int f_ended(void* io) { (void)io; return ++s_ended < s_loops; }
static const SailMediaIo IO = { f_open, f_read, f_close, f_ended };

static int decode(SailMedia* m, const char* yuv, const char* pcm)
{
    FILE* fy = fopen(yuv, "wb");
    FILE* fa = fopen(pcm, "wb");
    if (!fy || !fa) return 2;
    u32 n = 0, first = 0, last = 0, backwards = 0, a0 = 0, uneven = 0;
    u64 samples = 0;
    /* A clock that is always far ahead: every picture is due at once. */
    mtx_lock(&m->mtx);
    int end = 0;
    for (;;) {
        while (!m->eof || m->pic_n || m->pcm_n) {
            if (!m->pic_n && !m->pcm_n) { cnd_wait_ms(&m->cnd, &m->mtx, 5); continue; }
            while (m->pic_n) {
                Pic p = m->pic[m->pic_r];
                m->pic_r = (m->pic_r + 1) % PIC_CAP;
                m->pic_n--;
                fwrite(p.yuv, 1, p.w * p.h * 3 / 2, fy);
                free(p.yuv);
                if (!n) first = p.pts;
                else if ((s32)(p.pts - last) <= 0) backwards++;
                else if (p.pts - last < 3002 || p.pts - last > 3004) uneven++;
                last = p.pts;
                n++;
            }
            if (m->pcm_n && !samples) a0 = m->pcm_pts;
            while (m->pcm_n) {
                fwrite(m->pcm + m->pcm_r * MAX_CH, sizeof(float), MAX_CH, fa);
                pcm_skip(m, 1);
                samples++;
            }
            cnd_all(&m->cnd);
        }
        end = 1;
        break;
    }
    mtx_unlock(&m->mtx);
    fclose(fy);
    fclose(fa);
    CHECK(end && n > 0, "%u pictures, first %u last %u, header %llu..%llu", n, first, last,
          (unsigned long long)m->hdr.start_pts, (unsigned long long)m->hdr.end_pts);
    CHECK(!backwards, "picture times only go up (%u do not, %u uneven steps)", backwards, uneven);
    CHECK(samples > 0, "%llu sound frames from %u", (unsigned long long)samples, a0);
    return fails != 0;
}

static int play(SailMedia* m, u32 seconds, int mute)
{
    static float buf[256 * 2];
    u32 w, h, pts, apts = 0, n = 0, last = 0, bad = 0, silent = 0, blocks = 0, first = 0;
    s32 worst = 0;
    double peak = 0;
    sail_media_play(m, 0);
    const u64 t0 = now_ticks();
    u64 next = 0, began = 0;
    while (now_ticks() - t0 < seconds * 90000ull) {
        const u64 t = now_ticks() - t0;
        if (!mute && t >= next) {
            next += 480;                                  /* 256 frames at 48 kHz */
            if (sail_media_audio(m, buf, 256, &apts)) {
                blocks++;
                int any = 0;
                for (int i = 0; i < 512; i++) {
                    if (buf[i] != 0) any = 1;
                    if (buf[i] > peak) peak = buf[i];
                }
                if (!any) silent++;
            }
        }
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y) {
            if (!n) { first = pts; began = now_ticks(); }
            else if ((s32)(pts - last) <= 0) bad++;
            if (blocks > 20) {
                const s32 d = (s32)(pts - apts);
                if (abs(d) > abs(worst)) worst = d;
            }
            last = pts;
            n++;
            free(y);
        }
        sleep_ms(1);
    }
    const double real = (double)(now_ticks() - began) / 90000, movie = (double)(last - first) / 90000;
    CHECK(n > seconds * 25, "%u pictures of %ux%u in %u s", n, w, h, seconds);
    CHECK(!bad, "in order");
    CHECK(movie > real - 0.15 && movie < real + 0.15, "%.2f s of movie in %.2f s", movie, real);
    if (!mute) {
        CHECK(abs(worst) < 9000, "sound and picture at most %d ms apart", worst / 90);
        CHECK(blocks > seconds * 180, "%u sound blocks, %u all zero, peak %.3f", blocks, silent, peak);
    }

    sail_media_pause(m, 1);
    u32 got = 0;
    for (int i = 0; i < 30; i++) {
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y && i > 2) got++;
        free(y);
        if (!mute && sail_media_audio(m, buf, 256, &apts)) got++;
        sleep_ms(10);
    }
    CHECK(!got, "paused: nothing comes out");
    sail_media_pause(m, 0);
    for (int i = 0; i < 100 && !got; i++) {
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y) got = pts;
        free(y);
        if (!mute) sail_media_audio(m, buf, 256, &apts);
        sleep_ms(5);
    }
    CHECK(got && (s32)(got - last) < 27000, "goes on %d ms after the last one", (s32)(got - last) / 90);

    sail_media_stop(m);
    CHECK(!sail_media_picture(m, &w, &h, &pts), "stopped: no picture");
    sail_media_play(m, 0);
    for (got = 0; !got;) {
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y) got = pts;
        free(y);
        sleep_ms(1);
    }
    CHECK(got == first, "restart begins with the first picture (%u, was %u)", got, first);
    sail_media_close(m, 1);
    CHECK(s_opens == 1 && s_closes == 1, "file opened %d times, closed %d", s_opens, s_closes);
    return fails != 0;
}

/* Started paused: the first picture and no more, no sound, until it is let go. */
static int still(SailMedia* m, int mute)
{
    static float buf[256 * 2];
    u32 w, h, pts, apts, n = 0, first = 0, sound = 0, last = 0, bad = 0;
    for (int round = 0; round < 2; round++) {   /* twice: a stop starts it afresh */
        n = sound = 0;
        sail_media_play(m, 1);
        for (int i = 0; i < 100; i++) {
            u8* y = sail_media_picture(m, &w, &h, &pts);
            if (y) { n++; first = pts; free(y); }
            if (!mute && sail_media_audio(m, buf, 256, &apts)) sound++;
            sleep_ms(10);
        }
        CHECK(n == 1 && !sound, "started paused: %u picture (%u), %u sound blocks in 1 s", n, first, sound);
        if (!round) sail_media_stop(m);
    }
    sail_media_pause(m, 0);
    last = first;
    n = 0;
    const u64 t0 = now_ticks();
    u64 next = 0;
    while (now_ticks() - t0 < 2 * 90000) {
        if (!mute && now_ticks() - t0 >= next) { next += 480; sail_media_audio(m, buf, 256, &apts); }
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y) { if (pts <= last) bad++; last = pts; n++; free(y); }
        sleep_ms(1);
    }
    CHECK(n > 50 && !bad && last - first > 170000 && last - first < 190000,
          "let go: %u pictures, %.2f s of movie in 2 s", n, (double)(last - first) / 90000);
    sail_media_close(m, 1);
    return fails != 0;
}

static int to_end(SailMedia* m, int loops)
{
    static float buf[256 * 2];
    u32 w, h, pts, apts, n = 0, starts = 0;
    s_loops = loops;
    const u32 len = (u32)(m->hdr.end_pts - m->hdr.start_pts);
    const u64 t0 = now_ticks();
    u64 next = 0;
    u32 last = 0xFFFFFFFF;
    sail_media_play(m, 0);
    while (s_ended < loops && now_ticks() - t0 < (u64)len * (u32)loops + 90000 * 5) {
        if (now_ticks() - t0 >= next) { next += 480; sail_media_audio(m, buf, 256, &apts); }
        u8* y = sail_media_picture(m, &w, &h, &pts);
        if (y) { if (pts < last) starts++; last = pts; n++; free(y); }
        sleep_ms(1);
    }
    const double took = (double)(now_ticks() - t0) / 90000;
    CHECK(s_ended == loops, "ended() ran %d times", s_ended);
    CHECK(starts == (u32)loops, "the movie started %u times", starts);
    CHECK(took > (double)len * loops / 90000 - 0.3 && took < (double)len * loops / 90000 + 0.5 * loops,
          "%d x %.2f s took %.2f s, %u pictures", loops, (double)len / 90000, took, n);
    sleep_ms(50);
    CHECK(!sail_media_picture(m, &w, &h, &pts) && s_ended == loops, "then it is over");
    return fails != 0;
}

int main(int argc, char** argv)
{
    if (argc < 4) return 2;
    s_path = argv[2];
    u8 header[2048];
    FILE* f = fopen(s_path, "rb");
    if (!f || fread(header, 1, 2048, f) != 2048) { printf("cannot read %s\n", s_path); return 2; }
    fclose(f);
    SailMedia* m = sail_media_create(&IO, NULL);
    if (!m) return 2;
    const int rc = sail_media_open(m, 1, header);
    CHECK(rc == 0, "open: %d, %ux%u, %u channels", rc, m->width, m->height, m->channels);
    if (rc) return 1;
    if (!strcmp(argv[1], "decode") && argc > 4) return decode(m, argv[3], argv[4]);
    if (!strcmp(argv[1], "play")) return play(m, (u32)atoi(argv[3]), argc > 4);
    if (!strcmp(argv[1], "still")) return still(m, argc > 4);
    if (!strcmp(argv[1], "end")) return to_end(m, atoi(argv[3]));
    return 2;
}
