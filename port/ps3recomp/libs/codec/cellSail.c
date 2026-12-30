/*
 * ps3recomp - cellSail HLE. See cellSail.h; the playing itself is in
 * sail_media.c.
 *
 * Calls complete before they return, and report it through the title's event
 * callback in the order the real library does: transition, completion, settled
 * state. The natural end of a movie is reported from the player's worker
 * thread. s_mtx guards the tables only: it is never held while title code
 * runs or while the worker is waited for.
 */

#include "ps3emu/guest_call.h"
#include "cellSail.h"
#include "cellPamf.h"
#include "pamf_ps.h"
#include "sail_media.h"
#include "vdec_ffmpeg.h"
#include "../filesystem/cellFs.h"
#include "../guest_struct.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK s_mtx = SRWLOCK_INIT;
#define LOCK()       AcquireSRWLockExclusive(&s_mtx)
#define UNLOCK()     ReleaseSRWLockExclusive(&s_mtx)
#define SLEEP_1MS()  Sleep(1)
#define FSEEK64      _fseeki64
#else
#include <pthread.h>
#include <unistd.h>
static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()       pthread_mutex_lock(&s_mtx)
#define UNLOCK()     pthread_mutex_unlock(&s_mtx)
#define SLEEP_1MS()  usleep(1000)
#define FSEEK64      fseeko
#endif

extern uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                               uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7);

#define SAIL_ERR(e)  ((s32)CELL_SAIL_ERROR_##e)

#define MAX_DESCS    16
#define MAX_ADAPTERS 8
#define MAX_FRAMES   4u
#define URI_MAX      0x400u
#define HEADER_SIZE  0x800u

/* A descriptor's guest block: handle, URI, file header, and room for the
 * out-parameters of the title's file functions. */
#define DESC_URI     0x100u
#define DESC_HEADER  0x500u
#define DESC_SCRATCH 0xD00u
#define DESC_SIZE    0xE00u

/* The player's guest block for the worker: out-parameters, path, data. */
#define IO_PATH      0x100u
#define IO_DATA      0x500u
#define IO_DATA_SIZE 0x10000u
#define IO_SIZE      (IO_DATA + IO_DATA_SIZE)

/* Offsets in either scratch area. */
#define SCR_FD       0x00u
#define SCR_COUNT    0x08u
#define SCR_POS      0x10u

#define SAIL_PARAM_FS     0x21
#define SAIL_FS_DONE      0x80000701u     /* what the file functions return */
enum { FS_OPEN = 1, FS_CLOSE = 3, FS_FSTAT = 4, FS_READ = 5, FS_LSEEK = 6, FS_WORDS = 10 };

typedef struct {
    int   in_use;
    u32   ea, player_ea;
    s32   type;
    int   playable;
    char  uri[URI_MAX];
    u8    header[HEADER_SIZE];
} Desc;

typedef struct {
    int   in_use, sound;
    u32   ea;
    u32   cb[5], arg;
    int   has_format;
    u32   format[6];                /* as the title wrote it, by words */
    u32   buf[MAX_FRAMES], next;    /* guest pictures, or PCM blocks */
    u32   buf_size;
    u32   w, h;                     /* of the last picture */
    u32   cur, cur_session, cur_tag, cur_pts;   /* the picture on show; 0 = none */
} Adapter;

typedef struct {
    int   in_use;
    u32   ea, alloc_ea, cb, cb_arg;
    s32   state;
    int   paused;
    s32   repeat;
    u32   fs[FS_WORDS];
    int   has_fs;
    u32   sound_ea, gfx_ea;
    u32   list[MAX_DESCS], count, current;
    int   loaded;                   /* sail_media has the current movie */
    u32   session, start_pts;
    SailMedia* media;               /* made once, stays with the slot */

    /* Worker only. */
    u32   io_ea;
    FILE* file;
    u32   fd;
    u64   pos;
} Player;

static Player  s_players[CELL_SAIL_PLAYER_MAX];
static Desc    s_descs[MAX_DESCS];
static Adapter s_adapters[MAX_ADAPTERS];

/* ---- lookups (s_mtx held) ---- */

static Player* player_at(u32 ea)
{
    for (int i = 0; i < CELL_SAIL_PLAYER_MAX; i++)
        if (s_players[i].in_use && s_players[i].ea == ea) return &s_players[i];
    return NULL;
}

static Desc* desc_at(u32 ea)
{
    for (int i = 0; ea && i < MAX_DESCS; i++)
        if (s_descs[i].in_use && s_descs[i].ea == ea) return &s_descs[i];
    return NULL;
}

static Adapter* adapter_at(u32 ea, int sound)
{
    for (int i = 0; ea && i < MAX_ADAPTERS; i++)
        if (s_adapters[i].in_use && s_adapters[i].ea == ea && s_adapters[i].sound == sound)
            return &s_adapters[i];
    return NULL;
}

static Player* player_of_adapter(u32 ea, int sound)
{
    for (int i = 0; i < CELL_SAIL_PLAYER_MAX; i++)
        if (s_players[i].in_use && (sound ? s_players[i].sound_ea : s_players[i].gfx_ea) == ea)
            return &s_players[i];
    return NULL;
}

static Player* player_get(u32 ea)
{
    LOCK();
    Player* p = player_at(ea);
    UNLOCK();
    return p;
}

/* ---- guest memory through the title's allocator ---- */

static void guest_zero(u32 ea, u32 n)
{
    for (u32 i = 0; i < n; i += 4) vm_write32(ea + i, 0);
}

static u32 guest_alloc(u32 alloc_ea, u32 align, u32 size)
{
    if (!alloc_ea || !vm_read32(alloc_ea)) return 0;
    return (u32)ppu_guest_call(vm_read32(alloc_ea), vm_read32(alloc_ea + 8), align, size,
                               0, 0, 0, 0, 0);
}

static void guest_free(u32 alloc_ea, u32 align, u32 ea)
{
    if (ea && alloc_ea && vm_read32(alloc_ea + 4))
        ppu_guest_call(vm_read32(alloc_ea + 4), vm_read32(alloc_ea + 8), align, ea, 0, 0, 0, 0, 0);
}

/* The arguments are guest addresses. Read both callbacks before the first
 * write: the record may overlap the table. */
s32 cellSailMemAllocatorInitialize(CellSailMemAllocator* allocator,
                                   CellSailMemAllocatorFuncs* pFuncs, void* pArg)
{
    const u64 alloc_ea = (u64)(uintptr_t)allocator;
    const u64 funcs_ea = (u64)(uintptr_t)pFuncs;
    extern u32 ppu_vm_size;
    const u64 limit = ppu_vm_size ? ppu_vm_size : 0x100000000ull;
    if (!vm_base || !alloc_ea || !funcs_ea || (alloc_ea & 3) || (funcs_ea & 3) ||
        alloc_ea > limit || funcs_ea > limit ||
        12 > limit - alloc_ea || 8 > limit - funcs_ea)
        return SAIL_ERR(INVALID_ARG);
    const u32 alloc_opd = vm_read32((u32)funcs_ea);
    const u32 free_opd = vm_read32((u32)funcs_ea + 4);
    vm_write32((u32)alloc_ea, alloc_opd);
    vm_write32((u32)alloc_ea + 4, free_opd);
    vm_write32((u32)alloc_ea + 8, (u32)(uintptr_t)pArg);
    return CELL_OK;
}

/* ---- futures: mutex +0, cond +4, flags +8, result +0xC, userParam +0x10 ---- */

s32 cellSailFutureInitialize(u32 pSelf)
{
    if (!pSelf) return SAIL_ERR(INVALID_ARG);
    guest_zero(pSelf, 0x18);
    return CELL_OK;
}

s32 cellSailFutureFinalize(u32 pSelf)
{
    return pSelf ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailFutureSet(u32 pSelf, s32 result)
{
    if (!pSelf) return SAIL_ERR(INVALID_ARG);
    vm_write32(pSelf + 0xC, (u32)result);
    vm_write32(pSelf + 8, 1);
    return CELL_OK;
}

/* timeout in microseconds, 0 = wait for as long as it takes. */
s32 cellSailFutureGet(u32 pSelf, u64 timeout, u32 pResult)
{
    if (!pSelf) return SAIL_ERR(INVALID_ARG);
    for (u64 ms = 0; !vm_read32(pSelf + 8); ms++) {
        if (timeout && ms * 1000 >= timeout) return SAIL_ERR(NOT_AVAILABLE);
        SLEEP_1MS();
    }
    if (pResult) vm_write32(pResult, vm_read32(pSelf + 0xC));
    return CELL_OK;
}

/* ---- events: callback(arg, major << 32 | minor, arg0, arg1) ---- */

enum { EV_CALL_COMPLETED = 2, EV_STATE_CHANGED = 3, EV_STREAM_OPENED = 4,
       EV_STREAM_CLOSED = 5, EV_PAUSE_CHANGED = 7 };
enum { CALL_BOOT = 1, CALL_OPEN = 2, CALL_CLOSE = 3, CALL_START = 10, CALL_STOP = 11, CALL_NEXT = 12 };

static void notify(Player* p, u32 major, u32 minor, u64 arg0, u64 arg1)
{
    LOCK();
    const u32 cb = p->in_use ? p->cb : 0, arg = p->cb_arg;
    UNLOCK();
    if (cb && g_ps3_guest_caller)
        g_ps3_guest_caller(cb, arg, ((u64)major << 32) | minor, arg0, arg1, 0, 0, 0, 0);
}

static void set_state(Player* p, s32 state)
{
    LOCK();
    p->state = state;
    UNLOCK();
    notify(p, EV_STATE_CHANGED, 0, (u64)state, 0);
}

/* ---- files, through the title's functions or ours ---- */

static int fs_ok(u64 r) { return (u32)r == 0 || (u32)r == SAIL_FS_DONE; }

static const char* uri_path(const char* uri)
{
    static const char scheme[] = "x-cell-fs://";
    return strncmp(uri, scheme, sizeof(scheme) - 1) ? uri : uri + sizeof(scheme) - 1;
}

/* path_ea holds the path, scr is SCR_* scratch. 0 = opened. */
static int guest_open(const u32* fs, u32 path_ea, u32 scr, u32* fd)
{
    vm_write32(scr + SCR_FD, 0xFFFFFFFFu);
    const u64 r = ppu_guest_call(fs[FS_OPEN], path_ea, 0, scr + SCR_FD, 0, 0, 0, 0, 0);
    *fd = vm_read32(scr + SCR_FD);
    return fs_ok(r) && *fd != 0xFFFFFFFFu ? 0 : -1;
}

static void guest_close(const u32* fs, u32 fd)
{
    if (fs[FS_CLOSE]) ppu_guest_call(fs[FS_CLOSE], fd, 0, 0, 0, 0, 0, 0, 0);
}

static int guest_read(const u32* fs, u32 fd, u32 buf, u32 n, u32 scr)
{
    vm_write64(scr + SCR_COUNT, 0);
    const u64 r = ppu_guest_call(fs[FS_READ], fd, buf, n, scr + SCR_COUNT, 0, 0, 0, 0);
    if (!fs_ok(r)) return -1;
    const u64 got = vm_read64(scr + SCR_COUNT);
    return got <= n ? (int)got : -1;
}

static FILE* host_open(const char* path)
{
    char host[1024];
    if (cellfs_translate_path(path, host, sizeof(host)) != 0) return NULL;
    return fopen(host, "rb");
}

/* Fetch the file header into the descriptor, on the calling thread. */
static int probe(const u32* fs, int has_fs, Desc* d)
{
    const char* path = uri_path(d->uri);
    int got = -1;
    if (has_fs) {
        const u32 scr = d->ea + DESC_SCRATCH;
        u32 fd;
        if (guest_open(fs, d->ea + DESC_URI + (u32)(path - d->uri), scr, &fd)) return -1;
        got = guest_read(fs, fd, d->ea + DESC_HEADER, HEADER_SIZE, scr);
        guest_close(fs, fd);
        if (got == (int)HEADER_SIZE) memcpy(d->header, vm_base + d->ea + DESC_HEADER, HEADER_SIZE);
    } else {
        FILE* f = host_open(path);
        if (!f) return -1;
        got = (int)fread(d->header, 1, HEADER_SIZE, f);
        fclose(f);
        if (got == (int)HEADER_SIZE) memcpy(vm_base + d->ea + DESC_HEADER, d->header, HEADER_SIZE);
    }
    return got == (int)HEADER_SIZE ? 0 : -2;
}

/* The worker's four callbacks. source is the descriptor's address. */

static int io_open(void* ctx, u32 source)
{
    Player* p = (Player*)ctx;
    char uri[URI_MAX];
    LOCK();
    const Desc* d = desc_at(source);
    if (d) memcpy(uri, d->uri, sizeof(uri));
    UNLOCK();
    if (!d) return -1;
    const char* path = uri_path(uri);
    p->pos = 0;
    p->file = NULL;
    if (!p->has_fs) {
        p->file = host_open(path);
        return p->file ? 0 : -1;
    }
    if (!p->io_ea) return -1;
    memcpy(vm_base + p->io_ea + IO_PATH, path, strlen(path) + 1);
    return guest_open(p->fs, p->io_ea + IO_PATH, p->io_ea, &p->fd);
}

static int io_read(void* ctx, u64 off, void* dst, u32 n)
{
    Player* p = (Player*)ctx;
    if (p->file) {
        if (off != p->pos && FSEEK64(p->file, (long long)off, SEEK_SET)) return -1;
        const u32 got = (u32)fread(dst, 1, n, p->file);
        p->pos = off + got;
        return (int)got;
    }
    if (n > IO_DATA_SIZE) n = IO_DATA_SIZE;
    if (off != p->pos) {
        if (!p->fs[FS_LSEEK] ||
            !fs_ok(ppu_guest_call(p->fs[FS_LSEEK], p->fd, off, 0, p->io_ea + SCR_POS, 0, 0, 0, 0)))
            return -1;
        p->pos = off;
    }
    const int got = guest_read(p->fs, p->fd, p->io_ea + IO_DATA, n, p->io_ea);
    if (got > 0) {
        memcpy(dst, vm_base + p->io_ea + IO_DATA, (u32)got);
        p->pos += (u32)got;
    }
    return got;
}

static void io_close(void* ctx)
{
    Player* p = (Player*)ctx;
    if (p->file) fclose(p->file);
    else guest_close(p->fs, p->fd);
    p->file = NULL;
}

/* Load a descriptor's movie. The player goes on without one if it cannot be
 * played: Start then reports the end at once. */
static void load(Player* p, u32 desc_ea)
{
    u8 header[HEADER_SIZE];
    PamfHeaderInfo info;
    LOCK();
    const Desc* d = desc_at(desc_ea);
    const int playable = d && d->playable;
    if (playable) memcpy(header, d->header, HEADER_SIZE);
    p->loaded = 0;
    UNLOCK();
    if (!playable || !p->media) return;
    const int rc = sail_media_open(p->media, desc_ea, header);
    if (rc) {
        printf("[cellSail] this movie cannot be played (%d)%s\n", rc,
               rc == -2 ? ": no video decoder, see PS3RECOMP_FFMPEG_AVCODEC" : "");
        return;
    }
    pamf_parse_header(header, HEADER_SIZE, &info);
    LOCK();
    p->loaded = 1;
    p->start_pts = (u32)info.start_pts;
    p->session++;
    UNLOCK();
}

static u32 next_desc(const Player* p)       /* s_mtx held; 0 = none */
{
    for (u32 i = 0; i + 1 < p->count; i++)
        if (p->list[i] == p->current) return p->list[i + 1];
    return 0;
}

/* Go to the next descriptor while running. 0 if there is none. */
static int advance(Player* p, int called, u64 userParam)
{
    LOCK();
    const u32 old = p->current, next = next_desc(p);
    if (next) p->current = next;
    UNLOCK();
    if (!next) return 0;
    load(p, next);
    notify(p, EV_STREAM_CLOSED, 0, old, 0);
    notify(p, EV_STREAM_OPENED, 0, next, 0);
    if (called) notify(p, EV_CALL_COMPLETED, CALL_NEXT, 0, userParam);
    return 1;
}

static int io_ended(void* ctx)
{
    Player* p = (Player*)ctx;
    LOCK();
    const int running = p->in_use && p->state == CELL_SAIL_PLAYER_STATE_RUNNING;
    const s32 repeat = p->repeat;
    UNLOCK();
    if (!running) return 0;
    if (repeat == 1) return 1;                          /* the same one again */
    if (repeat == 2 && advance(p, 0, 0) && p->loaded)   /* through the list once */
        return p->state == CELL_SAIL_PLAYER_STATE_RUNNING;
    /* The title may have stopped the player while the events above ran. */
    if (p->state != CELL_SAIL_PLAYER_STATE_RUNNING) return 0;
    /* A movie that ends by itself goes from running straight to opened. The stop
     * transition belongs to a stop that was asked for, and titles tell the two
     * apart by it: BLJS10133 notes "running" and forgets it at the transition,
     * then closes an opened stream that ran out and starts one that was stopped,
     * so with a transition here every movie it played once began again. */
    set_state(p, CELL_SAIL_PLAYER_STATE_OPENED);
    return p->state == CELL_SAIL_PLAYER_STATE_RUNNING;  /* started again from the callback */
}

static const SailMediaIo s_io = { io_open, io_read, io_close, io_ended };

/* ---- player ---- */

/* Clear what the title could read before the first call that fills it. The
 * layout is opaque, so zero is all that is safe to write. */
#define SAIL_PLAYER_CLEAR   0x200u
#define SAIL_ADAPTER_CLEAR  0x100u

static void frames_free(u32 adapter_ea, int sound);

s32 cellSailPlayerFinalize(u32 pSelf)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    LOCK();
    p->state = CELL_SAIL_PLAYER_STATE_CLOSED;
    p->loaded = 0;
    UNLOCK();
    if (p->media) sail_media_close(p->media, 1);        /* the worker is out of guest memory */
    frames_free(p->sound_ea, 1);
    frames_free(p->gfx_ea, 0);
    guest_free(p->alloc_ea, 0x80, p->io_ea);
    LOCK();
    p->io_ea = 0;
    p->in_use = 0;
    UNLOCK();
    return CELL_OK;
}

s32 cellSailPlayerDestroy(u32 pSelf) { return cellSailPlayerFinalize(pSelf); }

s32 cellSailPlayerInitialize2(u32 pSelf, u32 pAllocator, u32 pCallback,
                              u32 pUserParam, u32 pAttribute, u32 pResource)
{
    (void)pAttribute; (void)pResource;
    printf("[cellSail] PlayerInitialize2(self=0x%08X alloc=0x%08X cb=0x%08X)\n",
           pSelf, pAllocator, pCallback);
    if (!pSelf) return SAIL_ERR(INVALID_ARG);
    /* PS3_NO_SAIL=1: let the title take its "no video" path. */
    if (getenv("PS3_NO_SAIL")) {
        printf("[cellSail] PS3_NO_SAIL -- reporting player creation failure\n");
        return SAIL_ERR(INVALID_ARG);
    }
    Player* p = player_get(pSelf);
    if (p) {                                /* the storage is reused, the old player is gone */
        if (p->media) sail_media_close(p->media, 1);
        LOCK();
        p->in_use = 0;
        UNLOCK();
    }
    LOCK();
    p = NULL;
    for (int i = 0; i < CELL_SAIL_PLAYER_MAX && !p; i++)
        if (!s_players[i].in_use) p = &s_players[i];
    if (p) {
        SailMedia* media = p->media;
        memset(p, 0, sizeof(*p));
        p->media = media;
        p->in_use = 1;
        p->ea = pSelf;
        p->alloc_ea = pAllocator;
        p->cb = pCallback;
        p->cb_arg = pUserParam;
    }
    UNLOCK();
    if (!p) return SAIL_ERR(MEMORY);
    guest_zero(pSelf, SAIL_PLAYER_CLEAR);
    return CELL_OK;
}

s32 cellSailPlayerSetParameter(u32 pSelf, s32 type, u64 param0, u64 param1)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    if (type == SAIL_PARAM_FS) {
        const u32 ea = (u32)param0;
        u32 fs[FS_WORDS] = {0};
        for (u32 i = 0; ea && i < FS_WORDS && (i + 1) * 4 <= (u32)param1; i++)
            fs[i] = vm_read32(ea + i * 4);
        LOCK();
        memcpy(p->fs, fs, sizeof(fs));
        p->has_fs = fs[FS_OPEN] && fs[FS_READ];
        UNLOCK();
    } else {
        printf("[cellSail] SetParameter(0x%X, 0x%llX, 0x%llX) ignored\n", type,
               (unsigned long long)param0, (unsigned long long)param1);
    }
    return CELL_OK;
}

s32 cellSailPlayerReplaceEventHandler(u32 pSelf, u32 pCallback, u32 pArg, u32 ppOldCallback, u32 ppOldArg)
{
    LOCK();
    Player* p = player_at(pSelf);
    u32 cb = 0, arg = 0;
    if (p) {
        cb = p->cb;
        arg = p->cb_arg;
        p->cb = pCallback;
        p->cb_arg = pArg;
    }
    UNLOCK();
    if (!p) return SAIL_ERR(INVALID_ARG);
    if (ppOldCallback) vm_write32(ppOldCallback, cb);
    if (ppOldArg) vm_write32(ppOldArg, arg);
    return CELL_OK;
}

s32 cellSailPlayerSetSoundAdapter(u32 pSelf, u32 index, u32 pAdapter)
{
    (void)index;
    LOCK();
    Player* p = player_at(pSelf);
    if (p) p->sound_ea = pAdapter;
    UNLOCK();
    return p ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailPlayerSetGraphicsAdapter(u32 pSelf, u32 index, u32 pAdapter)
{
    (void)index;
    LOCK();
    Player* p = player_at(pSelf);
    if (p) p->gfx_ea = pAdapter;
    UNLOCK();
    return p ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailPlayerBoot(u32 pSelf, u64 userParam)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    set_state(p, CELL_SAIL_PLAYER_STATE_BOOT_TRANSITION);
    notify(p, EV_CALL_COMPLETED, CALL_BOOT, 0, userParam);
    set_state(p, CELL_SAIL_PLAYER_STATE_CLOSED);
    return CELL_OK;
}

static int frames_alloc(Player* p, Adapter* a, u32 w, u32 h);

s32 cellSailPlayerOpenStream(u32 pSelf, u64 userParam)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    set_state(p, CELL_SAIL_PLAYER_STATE_OPEN_TRANSITION);

    if (p->has_fs && !p->io_ea) p->io_ea = guest_alloc(p->alloc_ea, 0x80, IO_SIZE);
    if (!p->media) p->media = sail_media_create(&s_io, p);
    LOCK();
    p->current = p->count ? p->list[0] : 0;
    const u32 cur = p->current;
    UNLOCK();
    load(p, cur);

    LOCK();
    Adapter* a = adapter_at(p->gfx_ea, 0);
    UNLOCK();
    if (p->loaded && a) {
        u32 w, h;
        sail_media_info(p->media, &w, &h, NULL);
        if (w && h) frames_alloc(p, a, w, h);
    }
    if (cur) notify(p, EV_STREAM_OPENED, 0, cur, 0);
    notify(p, EV_CALL_COMPLETED, CALL_OPEN, 0, userParam);
    set_state(p, CELL_SAIL_PLAYER_STATE_OPENED);
    return CELL_OK;
}

s32 cellSailPlayerCloseStream(u32 pSelf, u64 userParam)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    LOCK();
    p->state = CELL_SAIL_PLAYER_STATE_CLOSE_TRANSITION;
    const u32 cur = p->current;
    p->loaded = 0;
    UNLOCK();
    if (p->media) sail_media_close(p->media, 0);
    set_state(p, CELL_SAIL_PLAYER_STATE_CLOSE_TRANSITION);
    LOCK();
    p->current = 0;
    UNLOCK();
    if (cur) notify(p, EV_STREAM_CLOSED, 0, cur, 0);
    notify(p, EV_CALL_COMPLETED, CALL_CLOSE, 0, userParam);
    set_state(p, CELL_SAIL_PLAYER_STATE_CLOSED);
    return CELL_OK;
}

/* Start command: flags at +0xC, bit 1 = stay paused at the first picture.
 * Other start positions are not supported: playing begins at the start. */
s32 cellSailPlayerStart(u32 pSelf, u32 pCommand, u64 userParam)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    const int paused = pCommand ? (vm_read32(pCommand + 0xC) >> 1) & 1 : 0;
    if (pCommand && (vm_read32(pCommand) || vm_read32(pCommand + 4)))
        printf("[cellSail] start type %u, seek type %u: playing from the start\n",
               vm_read32(pCommand), vm_read32(pCommand + 4));
    LOCK();
    const int changed = p->paused != paused;
    p->paused = paused;
    Adapter* a = adapter_at(p->gfx_ea, 0);
    if (a) a->cur = 0;                      /* nothing of the last movie */
    UNLOCK();
    set_state(p, CELL_SAIL_PLAYER_STATE_START_TRANSITION);
    notify(p, EV_CALL_COMPLETED, CALL_START, 0, userParam);
    set_state(p, CELL_SAIL_PLAYER_STATE_RUNNING);
    /* A paused start is a change of the pause state like any other: titles
     * keep their own flag from this event. */
    if (changed) notify(p, EV_PAUSE_CHANGED, 0, (u64)paused, 0);
    LOCK();
    const int running = p->state == CELL_SAIL_PLAYER_STATE_RUNNING;
    const int loaded = p->loaded;
    UNLOCK();
    if (!running) return CELL_OK;           /* stopped from the callback */
    if (loaded) {
        sail_media_play(p->media, p->paused);
        return CELL_OK;
    }
    /* Nothing to play: over at once, which is what a title waiting out a
     * movie looks for. */
    set_state(p, CELL_SAIL_PLAYER_STATE_OPENED);
    return CELL_OK;
}

s32 cellSailPlayerStop(u32 pSelf, u64 userParam)
{
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    LOCK();
    p->state = CELL_SAIL_PLAYER_STATE_STOP_TRANSITION;
    UNLOCK();
    if (p->media) sail_media_stop(p->media);
    set_state(p, CELL_SAIL_PLAYER_STATE_STOP_TRANSITION);
    notify(p, EV_CALL_COMPLETED, CALL_STOP, 0, userParam);
    set_state(p, CELL_SAIL_PLAYER_STATE_OPENED);
    return CELL_OK;
}

s32 cellSailPlayerNext(u32 pSelf, u32 pCommand, u64 userParam)
{
    (void)pCommand;
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    if (p->state != CELL_SAIL_PLAYER_STATE_RUNNING) return SAIL_ERR(INVALID_STATE);
    if (!advance(p, 1, userParam)) return SAIL_ERR(EMPTY);
    if (p->state != CELL_SAIL_PLAYER_STATE_RUNNING) return CELL_OK;
    if (p->loaded) {
        sail_media_play(p->media, p->paused);
    } else {
        set_state(p, CELL_SAIL_PLAYER_STATE_OPENED);
    }
    return CELL_OK;
}

/* Calls complete before they return: there is never one to cancel. */
s32 cellSailPlayerCancel(u32 pSelf)
{
    return player_get(pSelf) ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailPlayerSetPaused(u32 pSelf, u32 paused)
{
    const int on = (paused & 0xFF) != 0;
    Player* p = player_get(pSelf);
    if (!p) return SAIL_ERR(INVALID_ARG);
    LOCK();
    const int changed = p->paused != on;
    p->paused = on;
    UNLOCK();
    if (!changed) return CELL_OK;
    if (p->media) sail_media_pause(p->media, on);
    notify(p, EV_PAUSE_CHANGED, 0, (u64)on, 0);
    return CELL_OK;
}

s32 cellSailPlayerIsPaused(u32 pSelf)
{
    Player* p = player_get(pSelf);
    return p ? p->paused : 0;
}

/* 0 stop at the end, 1 repeat the movie, 2 go through the list once. Both
 * return the mode, not a status. */
s32 cellSailPlayerSetRepeatMode(u32 pSelf, s32 repeatMode, u32 pCommand)
{
    (void)pCommand;
    LOCK();
    Player* p = player_at(pSelf);
    if (p) p->repeat = repeatMode;
    UNLOCK();
    return p ? repeatMode : SAIL_ERR(INVALID_ARG);
}

s32 cellSailPlayerGetRepeatMode(u32 pSelf, u32 pCommand)
{
    (void)pCommand;
    Player* p = player_get(pSelf);
    return p ? p->repeat : SAIL_ERR(INVALID_ARG);
}

/* ---- descriptors ---- */

s32 cellSailPlayerCreateDescriptor(u32 pSelf, s32 streamType, u32 pMediaInfo, u32 pUri, u32 ppDesc)
{
    (void)pMediaInfo;
    Player* p = player_get(pSelf);
    if (!p || !ppDesc) return SAIL_ERR(INVALID_ARG);
    char uri[URI_MAX];
    u32 n = 0;
    for (; pUri && n < URI_MAX - 1; n++)
        if (!(uri[n] = (char)vm_read8(pUri + n))) break;
    uri[n] = 0;

    const u32 ea = guest_alloc(p->alloc_ea, 0x80, DESC_SIZE);
    if (!ea) return SAIL_ERR(MEMORY);
    guest_zero(ea, DESC_SIZE);
    memcpy(vm_base + ea + DESC_URI, uri, n + 1);

    LOCK();
    Desc* d = NULL;
    for (int i = 0; i < MAX_DESCS && !d; i++)
        if (!s_descs[i].in_use) d = &s_descs[i];
    if (d) {
        memset(d, 0, sizeof(*d));
        d->in_use = 1;
        d->ea = ea;
        d->player_ea = pSelf;
        d->type = streamType;
        memcpy(d->uri, uri, n + 1);
    }
    UNLOCK();
    if (!d) {
        guest_free(p->alloc_ea, 0x80, ea);
        return SAIL_ERR(MEMORY);
    }
    if (streamType != CELL_SAIL_STREAM_PAMF) {
        printf("[cellSail] \"%s\": stream type %d is not supported, it will end at once\n", uri, streamType);
    } else {
        PamfHeaderInfo info;
        const int rc = probe(p->fs, p->has_fs, d);
        d->playable = rc == 0 && pamf_parse_header(d->header, HEADER_SIZE, &info) == 0;
        printf("[cellSail] \"%s\": %s\n", uri, d->playable ? "opened"
               : rc == -1 ? "cannot be opened, it will end at once"
                          : "is no PAMF, it will end at once");
    }
    vm_write32(ppDesc, ea);
    return CELL_OK;
}

static void list_remove(Player* p, u32 ea)      /* s_mtx held */
{
    u32 n = 0;
    for (u32 i = 0; i < p->count; i++)
        if (p->list[i] != ea) p->list[n++] = p->list[i];
    p->count = n;
}

s32 cellSailPlayerDestroyDescriptor(u32 pSelf, u32 pDesc)
{
    LOCK();
    Player* p = player_at(pSelf);
    Desc* d = desc_at(pDesc);
    if (p && d) {
        list_remove(p, pDesc);
        if (p->current == pDesc) p->current = 0;
        d->in_use = 0;
    }
    UNLOCK();
    if (!p || !d) return SAIL_ERR(INVALID_ARG);
    guest_free(p->alloc_ea, 0x80, pDesc);
    return CELL_OK;
}

s32 cellSailPlayerAddDescriptor(u32 pSelf, u32 pDesc)
{
    s32 rc = SAIL_ERR(INVALID_ARG);
    LOCK();
    Player* p = player_at(pSelf);
    if (p && desc_at(pDesc)) {
        rc = p->count < MAX_DESCS ? CELL_OK : SAIL_ERR(FULLED);
        if (rc == CELL_OK) p->list[p->count++] = pDesc;
    }
    UNLOCK();
    return rc;
}

s32 cellSailPlayerRemoveDescriptor(u32 pSelf, u32 ppDesc)
{
    LOCK();
    Player* p = player_at(pSelf);
    const u32 ea = p && p->count ? p->list[--p->count] : 0;
    const s32 left = p ? (s32)p->count : 0;
    UNLOCK();
    if (!p) return SAIL_ERR(INVALID_ARG);
    if (ppDesc) vm_write32(ppDesc, ea);
    return ea ? left : SAIL_ERR(EMPTY);
}

s32 cellSailPlayerGetDescriptorCount(u32 pSelf)
{
    Player* p = player_get(pSelf);
    return p ? (s32)p->count : SAIL_ERR(INVALID_ARG);
}

u32 cellSailPlayerGetCurrentDescriptor(u32 pSelf)
{
    Player* p = player_get(pSelf);
    return p ? p->current : 0;
}

/* For a PAMF the database is a CellPamfReader. */
s32 cellSailDescriptorCreateDatabase(u32 pDesc, u32 pDatabase, u32 size, u64 arg)
{
    (void)arg;
    LOCK();
    const Desc* d = desc_at(pDesc);
    const int playable = d && d->playable;
    UNLOCK();
    if (!d || !pDatabase || size < sizeof(CellPamfReader)) return SAIL_ERR(INVALID_ARG);
    if (!playable) return SAIL_ERR(UNSUPPORTED_STREAM);
    return cellPamfReaderInitialize((CellPamfReader*)(uintptr_t)pDatabase,
                                    (const void*)(uintptr_t)(pDesc + DESC_HEADER), HEADER_SIZE, 0);
}

s32 cellSailDescriptorDestroyDatabase(u32 pDesc, u32 pDatabase)
{
    (void)pDatabase;
    LOCK();
    const Desc* d = desc_at(pDesc);
    UNLOCK();
    return d ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailDescriptorGetStreamType(u32 pDesc)
{
    LOCK();
    const Desc* d = desc_at(pDesc);
    const s32 type = d ? d->type : SAIL_ERR(INVALID_ARG);
    UNLOCK();
    return type;
}

u32 cellSailDescriptorGetUri(u32 pDesc)
{
    LOCK();
    const Desc* d = desc_at(pDesc);
    UNLOCK();
    return d ? pDesc + DESC_URI : 0;
}

s32 cellSailDescriptorSetAutoSelection(u32 pDesc, u32 enable)
{
    (void)enable;
    LOCK();
    const Desc* d = desc_at(pDesc);
    UNLOCK();
    return d ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

/* Four words whose meaning is not known; reported as "none". */
s32 cellSailDescriptorGetCapabilities(u32 pDesc, u32 p0, u32 p1, u32 p2, u32 p3)
{
    LOCK();
    const Desc* d = desc_at(pDesc);
    UNLOCK();
    if (!d) return SAIL_ERR(INVALID_ARG);
    if (p0) vm_write32(p0, 0);
    if (p1) vm_write32(p1, 0);
    if (p2) vm_write32(p2, 0);
    if (p3) vm_write32(p3, 0);
    return CELL_OK;
}

/* ---- adapters ----
 *
 * The makeup, cleanup and formatChanged callbacks are not called: when the
 * real library does that has not been observed. */

static s32 adapter_init(u32 ea, u32 cbs, u32 arg, int sound, u32 cb_count)
{
    if (!ea) return SAIL_ERR(INVALID_ARG);
    u32 cb[5] = {0};
    for (u32 i = 0; cbs && i < cb_count; i++) cb[i] = vm_read32(cbs + i * 4);
    LOCK();
    Adapter* a = adapter_at(ea, sound);
    for (int i = 0; i < MAX_ADAPTERS && !a; i++)
        if (!s_adapters[i].in_use) a = &s_adapters[i];
    if (a) {
        memset(a, 0, sizeof(*a));
        a->in_use = 1;
        a->sound = sound;
        a->ea = ea;
        a->arg = arg;
        memcpy(a->cb, cb, sizeof(cb));
    }
    UNLOCK();
    if (!a) return SAIL_ERR(MEMORY);
    guest_zero(ea, SAIL_ADAPTER_CLEAR);
    return CELL_OK;
}

/* Pictures come from the title's own frame functions (alloc cb[3], free
 * cb[4]) if it has them, everything else from the player's allocator. */
static void frames_free(u32 adapter_ea, int sound)
{
    LOCK();
    Adapter* a = adapter_at(adapter_ea, sound);
    Player* p = player_of_adapter(adapter_ea, sound);
    u32 buf[MAX_FRAMES] = {0};
    if (a) {
        memcpy(buf, a->buf, sizeof(buf));
        memset(a->buf, 0, sizeof(a->buf));
        a->buf_size = 0;
        a->cur = 0;
    }
    UNLOCK();
    if (!a || !buf[0] || !p) return;
    if (!sound && a->cb[3]) {
        const u32 list = a->cb[4] ? guest_alloc(p->alloc_ea, 0x10, MAX_FRAMES * 4) : 0;
        if (!list) return;
        for (u32 i = 0; i < MAX_FRAMES; i++) vm_write32(list + i * 4, buf[i]);
        ppu_guest_call(a->cb[4], a->arg, MAX_FRAMES, list, 0, 0, 0, 0, 0);
        guest_free(p->alloc_ea, 0x10, list);
        return;
    }
    for (u32 i = 0; i < MAX_FRAMES; i++) guest_free(p->alloc_ea, 0x80, buf[i]);
}

static int bufs_get(Player* p, Adapter* a, u32 size)    /* 0 = there */
{
    if (a->buf[0] && a->buf_size >= size) return 0;
    frames_free(a->ea, a->sound);
    u32 buf[MAX_FRAMES] = {0};
    if (!a->sound && a->cb[3]) {
        const u32 list = guest_alloc(p->alloc_ea, 0x10, MAX_FRAMES * 4);
        if (!list) return -1;
        guest_zero(list, MAX_FRAMES * 4);
        const s32 rc = (s32)ppu_guest_call(a->cb[3], a->arg, size, MAX_FRAMES, list, 0, 0, 0, 0);
        for (u32 i = 0; rc >= 0 && i < MAX_FRAMES; i++) buf[i] = vm_read32(list + i * 4);
        guest_free(p->alloc_ea, 0x10, list);
    } else {
        for (u32 i = 0; i < MAX_FRAMES; i++) buf[i] = guest_alloc(p->alloc_ea, 0x80, size);
    }
    for (u32 i = 0; i < MAX_FRAMES; i++) {
        if (buf[i]) continue;
        printf("[cellSail] no memory for %u x %u bytes\n", MAX_FRAMES, size);
        if (a->sound || !a->cb[3])
            for (u32 k = 0; k < MAX_FRAMES; k++) guest_free(p->alloc_ea, 0x80, buf[k]);
        return -1;
    }
    LOCK();
    memcpy(a->buf, buf, sizeof(buf));
    a->buf_size = size;
    a->next = 0;
    UNLOCK();
    return 0;
}

/* ---- sound: coding s8 +0 (1 = float32), channels s8 +1, samples s16 +2,
 *             rate s32 +4, channel layout s32 +8 ---- */

s32 cellSailSoundAdapterInitialize(u32 pSelf, u32 pCallbacks, u32 pArg)
{
    return adapter_init(pSelf, pCallbacks, pArg, 1, 3);
}

static s32 adapter_finalize(u32 ea, int sound)
{
    frames_free(ea, sound);
    LOCK();
    Adapter* a = adapter_at(ea, sound);
    if (a) a->in_use = 0;
    Player* p = player_of_adapter(ea, sound);
    if (a && p) { if (sound) p->sound_ea = 0; else p->gfx_ea = 0; }
    UNLOCK();
    return a ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailSoundAdapterFinalize(u32 pSelf) { return adapter_finalize(pSelf, 1); }

static s32 set_format(u32 ea, u32 fmt, int sound, u32 words)
{
    if (!fmt) return SAIL_ERR(INVALID_ARG);
    u32 w[6] = {0};
    for (u32 i = 0; i < words; i++) w[i] = vm_read32(fmt + i * 4);
    LOCK();
    Adapter* a = adapter_at(ea, sound);
    if (a) {
        memcpy(a->format, w, sizeof(w));
        a->has_format = 1;
    }
    UNLOCK();
    return a ? CELL_OK : SAIL_ERR(INVALID_ARG);
}

s32 cellSailSoundAdapterSetPreferredFormat(u32 pSelf, u32 pFormat)
{
    return set_format(pSelf, pFormat, 1, 3);
}

s32 cellSailSoundAdapterGetFormat(u32 pSelf, u32 pFormat)
{
    LOCK();
    Adapter* a = adapter_at(pSelf, 1);
    Player* p = player_of_adapter(pSelf, 1);
    SailMedia* media = p && p->loaded ? p->media : NULL;
    const u32 samples = a && a->has_format ? a->format[0] & 0xFFFF : 256;
    UNLOCK();
    if (!a || !pFormat) return SAIL_ERR(INVALID_ARG);
    u32 ch = 2;
    if (media) sail_media_info(media, NULL, NULL, &ch);
    if (!ch) ch = 2;
    vm_write32(pFormat, 1u << 24 | ch << 16 | samples);
    vm_write32(pFormat + 4, 48000);
    vm_write32(pFormat + 8, ch == 1 ? 1 : 2);
    return CELL_OK;
}

/* Frame info of both adapters: buffer +0, session +4, tag +8, status +0xC,
 * pts +0x10. */
static void write_info(u32 ea, u32 buffer, u32 session, u32 tag, u64 pts)
{
    vm_write32(ea, buffer);
    vm_write32(ea + 4, session);
    vm_write32(ea + 8, tag);
    vm_write32(ea + 0xC, 0);
    vm_write64(ea + 0x10, pts);
}

s32 cellSailSoundAdapterGetFrame(u32 pSelf, u32 samples, u32 pInfo)
{
    enum { MAX_SAMPLES = 4096 };
    LOCK();
    Adapter* a = adapter_at(pSelf, 1);
    Player* p = player_of_adapter(pSelf, 1);
    const int playing = p && p->loaded && p->state == CELL_SAIL_PLAYER_STATE_RUNNING;
    const u32 session = p ? p->session : 0;
    UNLOCK();
    if (!a || !pInfo || !samples || samples > MAX_SAMPLES) return SAIL_ERR(INVALID_ARG);
    write_info(pInfo, 0, 0, 0, 0);
    if (!playing) return CELL_OK;

    float pcm[MAX_SAMPLES * 2];
    u32 pts = 0, ch = 0;
    sail_media_info(p->media, NULL, NULL, &ch);
    if (!ch || bufs_get(p, a, samples * ch * 4)) return CELL_OK;
    if (!sail_media_audio(p->media, pcm, samples, &pts)) return CELL_OK;
    const u32 tag = a->next;
    const u32 dst = a->buf[tag];
    if (!dst) return CELL_OK;
    for (u32 i = 0; i < samples * ch; i++) {
        u32 bits;
        memcpy(&bits, &pcm[i], 4);
        vm_write32(dst + i * 4, bits);
    }
    a->next = (tag + 1) % MAX_FRAMES;
    write_info(pInfo, dst, session, tag, pts);
    return CELL_OK;
}

/* The title reports when a block or picture came out. The movie's clock
 * follows the sound it pulls, so there is nothing to correct. */
s32 cellSailSoundAdapterUpdateAvSync(u32 pSelf, u32 tag, u64 time)
{
    (void)pSelf; (void)tag; (void)time;
    return CELL_OK;
}

/* 90 kHz movie time to microseconds from the start of the movie. */
s32 cellSailSoundAdapterPtsToTimePosition(u32 pSelf, u64 pts, u32 pTime)
{
    LOCK();
    Player* p = player_of_adapter(pSelf, 1);
    const u64 start = p ? p->start_pts : 0;
    UNLOCK();
    if (!p || !pTime) return SAIL_ERR(INVALID_ARG);
    vm_write64(pTime, pts > start ? (pts - start) * 100 / 9 : 0);
    return CELL_OK;
}

/* ---- graphics: coding s8 +0 (0 ARGB, 1 RGBA, 2 UYVY, 3 YUV420), scan +1,
 *      bits +2, rate +3, width s16 +4, height s16 +6, pitch s32 +8,
 *      alpha s32 +0xC, matrix s8 +0x10, aspect +0x11, range +0x12 ---- */

s32 cellSailGraphicsAdapterInitialize(u32 pSelf, u32 pCallbacks, u32 pArg)
{
    return adapter_init(pSelf, pCallbacks, pArg, 0, 5);
}

s32 cellSailGraphicsAdapterFinalize(u32 pSelf) { return adapter_finalize(pSelf, 0); }

s32 cellSailGraphicsAdapterSetPreferredFormat(u32 pSelf, u32 pFormat)
{
    return set_format(pSelf, pFormat, 0, 5);
}

static u32 gfx_coding(const Adapter* a)
{
    const u32 c = a->has_format ? a->format[0] >> 24 : 1;
    return c <= 3 ? c : 1;
}

static u32 gfx_pitch(u32 coding, u32 w) { return coding <= 1 ? w * 4 : coding == 2 ? w * 2 : w; }

static u32 gfx_matrix(const Adapter* a, u32 h)
{
    const u32 m = a->has_format ? a->format[4] >> 24 : 0xFF;
    return m <= 1 ? m : h >= 720;
}

static int frames_alloc(Player* p, Adapter* a, u32 w, u32 h)
{
    const u32 coding = gfx_coding(a), pitch = gfx_pitch(coding, w);
    a->w = w;
    a->h = h;
    return bufs_get(p, a, coding == 3 ? pitch * h * 3 / 2 : pitch * h);
}

s32 cellSailGraphicsAdapterGetFormat(u32 pSelf, u32 pFormat)
{
    LOCK();
    Adapter* a = adapter_at(pSelf, 0);
    UNLOCK();
    if (!a || !pFormat) return SAIL_ERR(INVALID_ARG);
    const u32 coding = gfx_coding(a);
    const u32 w1 = a->has_format ? a->format[4] : 0xFF010100u;
    u32 rate = a->has_format ? a->format[0] & 0xFF : 0xFF;
    if (rate == 0xFF) rate = 3;             /* 29.97 */
    vm_write32(pFormat, coding << 24 | 0u << 16 | 8u << 8 | rate);
    vm_write32(pFormat + 4, a->w << 16 | a->h);
    vm_write32(pFormat + 8, gfx_pitch(coding, a->w));
    vm_write32(pFormat + 0xC, a->has_format ? a->format[3] : 0xFF);
    vm_write32(pFormat + 0x10, gfx_matrix(a, a->h) << 24 | (w1 & 0x00FFFF00u));
    return CELL_OK;
}

/* The picture due now, which is the one before until the next is. Titles call
 * this once per frame and draw what they get: an error means a frame without
 * the movie. */
s32 cellSailGraphicsAdapterGetFrame(u32 pSelf, u32 pInfo)
{
    LOCK();
    Adapter* a = adapter_at(pSelf, 0);
    Player* p = player_of_adapter(pSelf, 0);
    const int playing = p && p->loaded && p->state == CELL_SAIL_PLAYER_STATE_RUNNING;
    const u32 session = p ? p->session : 0;
    UNLOCK();
    if (!a || !pInfo) return SAIL_ERR(INVALID_ARG);
    if (!playing) return SAIL_ERR(EMPTY);

    u32 w, h, pts;
    u8* yuv = sail_media_picture(p->media, &w, &h, &pts);
    if (!yuv) {
        if (!a->cur) return SAIL_ERR(EMPTY);
        write_info(pInfo, a->cur, a->cur_session, a->cur_tag, a->cur_pts);
        return CELL_OK;
    }
    if (frames_alloc(p, a, w, h)) {
        free(yuv);
        return SAIL_ERR(MEMORY);
    }
    const u32 tag = a->next;
    const u32 dst = a->buf[tag];
    vdec_store_picture(dst, yuv, w, h, gfx_coding(a), gfx_matrix(a, h),
                       (u8)(a->has_format ? a->format[3] : 0xFF));
    free(yuv);
    a->next = (tag + 1) % MAX_FRAMES;
    a->cur = dst;
    a->cur_session = session;
    a->cur_tag = tag;
    a->cur_pts = pts;
    write_info(pInfo, dst, session, tag, pts);
    return CELL_OK;
}

s32 cellSailGraphicsAdapterUpdateAvSync(u32 pSelf, u32 tag, u64 time)
{
    (void)pSelf; (void)tag; (void)time;
    return CELL_OK;
}

/* ---- MP4 and AVI are not supported ---- */

static s32 unsupported(const char* what)
{
    printf("[cellSail] %s: MP4 and AVI are not supported\n", what);
    return SAIL_ERR(UNSUPPORTED_STREAM);
}

s32 cellSailMp4MovieGetMovieInfo(u32 pSelf, u32 pInfo)
{ (void)pSelf; (void)pInfo; return unsupported("Mp4MovieGetMovieInfo"); }
s32 cellSailMp4MovieGetTrackByTypeAndIndex(u32 pSelf, u32 type, u32 index, u32 pTrack)
{ (void)pSelf; (void)type; (void)index; (void)pTrack; return unsupported("Mp4MovieGetTrackByTypeAndIndex"); }
s32 cellSailMp4TrackGetTrackInfo(u32 pSelf, u32 pInfo)
{ (void)pSelf; (void)pInfo; return unsupported("Mp4TrackGetTrackInfo"); }
s32 cellSailAviMovieGetMovieInfo(u32 pSelf, u32 pInfo)
{ (void)pSelf; (void)pInfo; return unsupported("AviMovieGetMovieInfo"); }
s32 cellSailAviMovieGetHeader(u32 pSelf, u32 pHeader)
{ (void)pSelf; (void)pHeader; return unsupported("AviMovieGetHeader"); }
