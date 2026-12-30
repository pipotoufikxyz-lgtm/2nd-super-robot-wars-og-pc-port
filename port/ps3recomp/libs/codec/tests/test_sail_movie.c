/*
 * test_sail_movie - two movies through cellSail's guest interface.
 *
 *   test_sail_movie FIRST.pam SECOND.pam [PICTURE.rgba]
 *
 * Plays FIRST for two seconds, pauses, goes to SECOND with Next and lets that
 * end by itself. The title's side (allocator, files, events) is played by
 * ppu_guest_call below. PICTURE gets one picture as the title would draw it.
 * SECOND should be short. Not run by ctest: there are no free PAMF files.
 */
#include "../cellSail.h"
#include "../cellPamf.h"
#include "../../../runtime/ppu/ppu_memory.h"
#include "ps3emu/guest_call.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define sleep_ms(n) Sleep(n)
#define seek64 _fseeki64
static u64 now_ms(void) { return GetTickCount64(); }
#else
#include <time.h>
#include <unistd.h>
#define sleep_ms(n) usleep((n) * 1000)
#define seek64 fseeko
static u64 now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
#endif

uint8_t* vm_base;
const void* function_table;
unsigned function_table_count;
uint32_t ppu_prof_resolve_host(void* fn) { (void)fn; return 0; }

static int fails;
#define CHECK(c, ...) do { const int ok_ = (c); printf(ok_ ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); \
                           printf("\n"); fflush(stdout); if (!ok_) fails++; } while (0)

/* ---- the title's functions: the "descriptor" address is the number ---- */
enum { F_ALLOC = 0x100, F_FREE = 0x110, F_OPEN = 0x120, F_CLOSE = 0x130, F_FSTAT = 0x140,
       F_READ = 0x150, F_LSEEK = 0x160, F_NOP = 0x170, F_PICS = 0x180, F_PICS_FREE = 0x190, F_EVENT = 0x1A0 };

static const char* s_name[2];
static FILE* s_fd[16];
static int s_opens, s_closes, s_bad;
static u32 s_top = 0x100000;
static volatile long s_live;
static u32 s_pic_bytes, s_pic_allocs, s_pic_frees;

static u32 bump(u32 align, u32 size)
{
    s_top = (s_top + align - 1) & ~(align - 1);
    const u32 ea = s_top;
    s_top += size;
    memset(vm_base + ea, 0xCD, size);
    return ea;
}

uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                        uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)a4; (void)a5; (void)a6; (void)a7;
    switch (opd) {
    case F_ALLOC: if (a0 != 0xAAAA) s_bad++; s_live++; return bump((u32)a1, (u32)a2);
    case F_FREE:  if (a0 != 0xAAAA || !a2) s_bad++; s_live--; return 0;
    case F_PICS:
        if (a0 != 0xBBBB) s_bad++;
        s_pic_bytes = (u32)a1;
        for (u32 i = 0; i < a2; i++) vm_write32((u32)a3 + i * 4, bump(0x80, (u32)a1));
        s_pic_allocs++;
        return 0;
    case F_PICS_FREE: s_pic_frees++; return 0;
    case F_OPEN: {
        const char* p = (const char*)vm_base + (u32)a0;
        const char* n = !strcmp(p, "/m/a.pam") ? s_name[0] : !strcmp(p, "/m/b.pam") ? s_name[1] : NULL;
        for (int i = 3; n && i < 16; i++)
            if (!s_fd[i] && (s_fd[i] = fopen(n, "rb"))) { s_opens++; vm_write32((u32)a2, (u32)i); return (u64)(s64)(s32)0x80000701; }
        return (u64)-1;
    }
    case F_CLOSE: s_closes++; fclose(s_fd[a0]); s_fd[a0] = NULL; return (u64)(s64)(s32)0x80000701;
    case F_READ:  vm_write64((u32)a3, fread(vm_base + (u32)a1, 1, (size_t)a2, s_fd[a0])); return (u64)(s64)(s32)0x80000701;
    case F_LSEEK: if (seek64(s_fd[a0], (long long)a1, (int)a2)) return (u64)-1; vm_write64((u32)a3, a1); return 0;
    }
    s_bad++;
    return 0;
}

static struct { u32 major, minor; u64 arg0, arg1; } s_ev[64];
static volatile int s_nev;
static void on_event(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)a4; (void)a5; (void)a6; (void)a7;
    if (opd != F_EVENT || a0 != 0xCCCC || s_nev == 64) { s_bad++; return; }
    s_ev[s_nev].major = (u32)(a1 >> 32);
    s_ev[s_nev].minor = (u32)a1;
    s_ev[s_nev].arg0 = a2;
    s_ev[s_nev].arg1 = a3;
    s_nev++;
    if (a1 == (2ull << 32 | 1)) cellSailFutureSet((u32)a3, (s32)a2);    /* boot, as the game does */
}
extern ps3_guest_caller_fn g_ps3_guest_caller;

/* events as text: "3:3 4:desc 2/2 3:4" */
static void events(char* out, u32 a, u32 b)
{
    *out = 0;
    for (int i = 0; i < s_nev; i++) {
        char w[40];
        if (s_ev[i].major == 2) snprintf(w, sizeof(w), "2/%u ", s_ev[i].minor);
        else if (s_ev[i].major == 4 || s_ev[i].major == 5)
            snprintf(w, sizeof(w), "%u:%s ", s_ev[i].major, s_ev[i].arg0 == a ? "a" : s_ev[i].arg0 == b ? "b" : "?");
        else snprintf(w, sizeof(w), "%u:%u ", s_ev[i].major, (u32)s_ev[i].arg0);
        strcat(out, w);
    }
    s_nev = 0;
}
#define EVENTS(want) do { char e[2048]; events(e, da, db); CHECK(!strcmp(e, want), "events %s", e); } while (0)

enum { ALLOC = 0x1000, FUNCS = 0x1010, FS = 0x1020, GFXCB = 0x1050, SNDCB = 0x1070, PLAYER = 0x2000,
       GFX = 0x3000, SND = 0x3200, FUT = 0x3400, RESULT = 0x3500, FMT = 0x3600, DB = 0x3700, CMD = 0x3800,
       INFO = 0x3900, URI = 0x3A00 };

typedef struct { u32 pics, shown, empty, blocks, loud, bad_order, session; u64 first, last; s64 apart; } Run;

/* Pull like the game: a sound thread's 256-frame blocks, a picture per 1/60 s. */
static int s_until_event;
static u32 s_tag = 99, s_session;       /* of the picture on show */
static void run(Run* r, u32 ms, const char* save)
{
    memset(r, 0, sizeof(*r));
    const u64 t0 = now_ms();
    u64 blocks = 0, frames = 0, apts = 0;
    while (now_ms() - t0 < ms && !(s_until_event && s_nev)) {
        const u64 t = now_ms() - t0;
        for (; blocks * 256 < t * 48; blocks++) {
            if (cellSailSoundAdapterGetFrame(SND, 256, INFO) < 0 || !vm_read32(INFO)) continue;
            if (!vm_read32(INFO + 4)) s_bad++;
            r->blocks++;
            apts = vm_read64(INFO + 0x10);
            for (u32 i = 0; i < 512; i++) {
                u32 b = vm_read32(vm_read32(INFO) + i * 4);
                float f;
                memcpy(&f, &b, 4);
                if (f > 0.01f || f < -0.01f) { r->loud++; break; }
            }
        }
        for (; frames * 1000 < t * 60; frames++) {
            if (cellSailGraphicsAdapterGetFrame(GFX, INFO) < 0) { r->empty++; continue; }
            if (!vm_read32(INFO)) s_bad++;
            r->shown++;
            if (vm_read32(INFO + 8) == s_tag && vm_read32(INFO + 4) == s_session) continue;   /* still that one */
            s_tag = vm_read32(INFO + 8);
            s_session = vm_read32(INFO + 4);
            const u64 pts = vm_read64(INFO + 0x10);
            if (!r->pics++) r->first = pts;
            else if (pts <= r->last) r->bad_order++;
            r->last = pts;
            r->session = vm_read32(INFO + 4);
            s64 d = (s64)(apts - pts);
            if (d < 0) d = -d;
            if (r->pics > 2 && d > r->apart) r->apart = d;
            if (save && r->pics == 40) {
                FILE* f = fopen(save, "wb");
                if (f) { fwrite(vm_base + vm_read32(INFO), 1, s_pic_bytes, f); fclose(f); }
                printf("saved the picture of time %llu\n", (unsigned long long)pts);
            }
        }
        sleep_ms(1);
    }
}

static u32 descriptor(const char* uri)
{
    strcpy((char*)vm_base + URI, uri);
    const s32 rc = cellSailPlayerCreateDescriptor(PLAYER, 0, 0, URI, RESULT);
    return rc ? 0 : vm_read32(RESULT);
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_sail_movie FIRST.pam SECOND.pam [PICTURE.rgba]\n"); return 2; }
    s_name[0] = argv[1];
    s_name[1] = argv[2];
    vm_base = (uint8_t*)calloc(1, 0x8000000);
    if (!vm_base) return 2;
    g_ps3_guest_caller = on_event;
    u32 da = 0, db = 0;
    Run r;

    vm_write32(FUNCS, F_ALLOC); vm_write32(FUNCS + 4, F_FREE);
    static const u32 fs[10] = { 0, F_OPEN, 0, F_CLOSE, F_FSTAT, F_READ, F_LSEEK, F_NOP, 0, 0 };
    for (int i = 0; i < 10; i++) vm_write32(FS + i * 4, fs[i]);
    static const u32 gc[5] = { F_NOP, F_NOP, F_NOP, F_PICS, F_PICS_FREE };
    for (int i = 0; i < 5; i++) vm_write32(GFXCB + i * 4, gc[i]);
    for (int i = 0; i < 3; i++) vm_write32(SNDCB + i * 4, F_NOP);
    cellSailMemAllocatorInitialize((void*)(uintptr_t)ALLOC, (void*)(uintptr_t)FUNCS, (void*)(uintptr_t)0xAAAA);
    CHECK(cellSailPlayerInitialize2(PLAYER, ALLOC, F_EVENT, 0xCCCC, 0, 0) == 0, "player");
    CHECK(cellSailPlayerSetParameter(PLAYER, 0x21, FS, 0x28) == 0, "file functions");
    CHECK(cellSailGraphicsAdapterInitialize(GFX, GFXCB, 0xBBBB) == 0 &&
          cellSailSoundAdapterInitialize(SND, SNDCB, 0) == 0 &&
          cellSailPlayerSetGraphicsAdapter(PLAYER, 0, GFX) == 0 &&
          cellSailPlayerSetSoundAdapter(PLAYER, 0, SND) == 0, "adapters");
    vm_write32(FMT, 0x01FFFFFF); vm_write32(FMT + 4, 0xFFFFFFFF); vm_write32(FMT + 8, 0xFFFFFFFF);
    vm_write32(FMT + 0xC, 0xFF); vm_write32(FMT + 0x10, 0x01FFFF00);
    CHECK(cellSailGraphicsAdapterSetPreferredFormat(GFX, FMT) == 0, "RGBA wanted");

    cellSailFutureInitialize(FUT);
    CHECK(cellSailPlayerBoot(PLAYER, FUT) == 0 && cellSailFutureGet(FUT, 0, RESULT) == 0 && vm_read32(RESULT) == 0, "boot");
    EVENTS("3:1 2/1 3:2 ");

    da = descriptor("x-cell-fs:///m/a.pam");
    db = descriptor("x-cell-fs:///m/b.pam");
    CHECK(da && db && da != db, "descriptors 0x%X 0x%X", da, db);
    CHECK(!strcmp((char*)vm_base + cellSailDescriptorGetUri(da), "x-cell-fs:///m/a.pam") &&
          cellSailDescriptorGetStreamType(da) == 0, "URI and type");
    CHECK(cellSailDescriptorCreateDatabase(da, DB, 0x80, 0) == 0 &&
          cellPamfReaderGetNumberOfStreams((void*)(uintptr_t)DB) == 2, "database: 2 streams");
    cellPamfReaderGetPresentationStartTime((void*)(uintptr_t)DB, (void*)(uintptr_t)RESULT);
    const u64 start = vm_read64(RESULT);
    CHECK(cellSailPlayerAddDescriptor(PLAYER, da) == 0 && cellSailPlayerAddDescriptor(PLAYER, db) == 0 &&
          cellSailPlayerGetDescriptorCount(PLAYER) == 2, "both added");
    CHECK(cellSailPlayerGetCurrentDescriptor(PLAYER) == 0, "none is current before open");
    cellSailPlayerSetRepeatMode(PLAYER, 2, 0);
    CHECK(cellSailPlayerGetRepeatMode(PLAYER, 0) == 2, "repeat mode");

    CHECK(cellSailPlayerOpenStream(PLAYER, 0) == 0 && cellSailPlayerGetCurrentDescriptor(PLAYER) == da, "open");
    EVENTS("3:3 4:a 2/2 3:4 ");
    CHECK(cellSailGraphicsAdapterGetFrame(GFX, INFO) < 0, "no picture before start");
    CHECK(cellSailSoundAdapterGetFrame(SND, 256, INFO) == 0 && !vm_read32(INFO), "no sound before start");
    cellSailGraphicsAdapterGetFormat(GFX, FMT + 0x40);
    const u32 w = vm_read32(FMT + 0x44) >> 16, h = vm_read32(FMT + 0x44) & 0xFFFF;
    CHECK(w && h && vm_read32(FMT + 0x48) == w * 4 && s_pic_bytes == w * h * 4, "format %ux%u", w, h);

    CHECK(cellSailPlayerStart(PLAYER, CMD, 0) == 0, "start");
    EVENTS("3:5 2/10 3:6 ");
    run(&r, 2000, argc > 3 ? argv[3] : NULL);
    CHECK(r.pics >= 55 && r.pics <= 61 && !r.bad_order, "%u pictures in 2 s, in order", r.pics);
    CHECK(r.shown >= 115 && r.empty <= 15, "a picture at %u of %u frames", r.shown, r.shown + r.empty);
    CHECK(r.blocks > 300 && r.loud, "%u sound blocks, %u with a signal", r.blocks, r.loud);
    CHECK(r.apart <= 4500, "sound and picture at most %lld ms apart", (long long)r.apart / 90);
    cellSailSoundAdapterPtsToTimePosition(SND, start + 90000, RESULT);
    CHECK(vm_read64(RESULT) == 1000000, "one second is %llu us", (unsigned long long)vm_read64(RESULT));

    const u64 before = r.last;
    CHECK(cellSailPlayerSetPaused(PLAYER, 1) == 0 && cellSailPlayerIsPaused(PLAYER) == 1, "pause");
    run(&r, 400, NULL);
    /* One more may have come due between the last look and the pause. */
    CHECK((!r.pics || (r.pics == 1 && r.first == before + 3003)) && !r.blocks && r.shown && !r.empty,
          "paused: a picture %u times, %u new, %u empty, %u sound blocks", r.shown, r.pics, r.empty, r.blocks);
    cellSailPlayerSetPaused(PLAYER, 0);
    run(&r, 300, NULL);
    CHECK(r.pics && r.first - before <= 9009, "goes on %llu ms later in the movie", (unsigned long long)(r.first - before) / 90);
    EVENTS("7:1 7:0 ");
    const u32 session = r.session;

    CHECK(cellSailPlayerNext(PLAYER, 0, 0) == 0 && cellSailPlayerGetCurrentDescriptor(PLAYER) == db, "next");
    EVENTS("5:a 4:b 2/12 ");
    const u64 t0 = now_ms();
    s_until_event = 1;
    run(&r, 60000, NULL);
    s_until_event = 0;
    const s64 took = (s64)(now_ms() - t0), length = (s64)(r.last - r.first + 3003) / 90;
    CHECK(took > length - 100 && took < length + 400, "second movie: %u pictures, %lld ms, took %lld ms",
          r.pics, (long long)length, (long long)took);
    CHECK(r.session != session && !r.bad_order, "a new session: %u, was %u", r.session, session);
    sleep_ms(50);
    EVENTS("3:7 3:4 ");
    CHECK(cellSailPlayerNext(PLAYER, 0, 0) < 0, "no next one");

    /* Start again from OPENED, stop in the middle, close. */
    CHECK(cellSailPlayerStart(PLAYER, 0, 0) == 0, "start again");
    run(&r, 500, NULL);
    CHECK(r.pics >= 8 && r.first <= start + 9009, "%u pictures, from the start", r.pics);
    cellSailPlayerStop(PLAYER, 0);
    run(&r, 100, NULL);
    CHECK(!r.shown && !r.blocks, "nothing after stop");
    EVENTS("3:5 2/10 3:6 3:7 2/11 3:4 ");

    /* Started paused: the title hears of it, gets the first picture and lets go. */
    vm_write32(CMD + 0xC, 2);
    s_tag = 99;
    CHECK(cellSailPlayerStart(PLAYER, CMD, 0) == 0 && cellSailPlayerIsPaused(PLAYER) == 1, "start paused");
    EVENTS("3:5 2/10 3:6 7:1 ");
    run(&r, 500, NULL);
    CHECK(r.pics == 1 && r.shown > 5 && !r.blocks && r.first <= start + 9009,
          "one picture, shown %u times, %u sound blocks", r.shown, r.blocks);
    cellSailPlayerSetPaused(PLAYER, 0);
    run(&r, 500, NULL);
    CHECK(r.pics >= 8 && !r.bad_order && !r.empty, "goes on: %u pictures", r.pics);
    cellSailPlayerStop(PLAYER, 0);
    vm_write32(CMD + 0xC, 0);
    cellSailPlayerCloseStream(PLAYER, 0);
    EVENTS("7:0 3:7 2/11 3:4 3:8 5:b 2/3 3:2 ");

    const s32 left = cellSailPlayerRemoveDescriptor(PLAYER, RESULT);
    CHECK(left == 1 && vm_read32(RESULT) == db, "remove takes the last one, %d left", left);
    cellSailPlayerDestroyDescriptor(PLAYER, db);
    cellSailPlayerDestroyDescriptor(PLAYER, da);        /* still in the list */
    CHECK(cellSailPlayerGetDescriptorCount(PLAYER) == 0, "list empty");

    /* A missing file ends at once instead of hanging the title. */
    da = descriptor("x-cell-fs:///m/none.pam");
    cellSailPlayerAddDescriptor(PLAYER, da);
    cellSailPlayerOpenStream(PLAYER, 0);
    cellSailPlayerStart(PLAYER, 0, 0);
    cellSailPlayerCloseStream(PLAYER, 0);
    EVENTS("3:3 4:a 2/2 3:4 3:5 2/10 3:6 3:7 3:4 3:8 5:a 2/3 3:2 ");
    cellSailPlayerDestroyDescriptor(PLAYER, da);

    CHECK(cellSailPlayerFinalize(PLAYER) == 0 && cellSailPlayerBoot(PLAYER, 0) < 0, "finalize");
    CHECK(cellSailGraphicsAdapterFinalize(GFX) == 0 && cellSailSoundAdapterFinalize(SND) == 0, "adapters gone");
    CHECK(s_live == 0, "%ld blocks of the title's memory left", s_live);
    CHECK(s_pic_allocs && s_pic_allocs == s_pic_frees, "pictures allocated %u times, freed %u", s_pic_allocs, s_pic_frees);
    CHECK(s_opens == s_closes, "%d files opened, %d closed", s_opens, s_closes);
    CHECK(!s_bad, "%d wrong calls to the title", s_bad);
    printf(fails ? "FAIL: %d\n" : "PASS\n", fails);
    return fails != 0;
}
