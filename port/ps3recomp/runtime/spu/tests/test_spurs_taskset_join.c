/*
 * Shutdown and join of a SPURS taskset (runtime/spu/spu_workload.c and the
 * taskset system calls in runtime/spu/spu_channels.c).
 *
 * A title ends a taskset with cellSpursShutdownTaskset and frees its memory
 * after cellSpursJoinTaskset. So the join has to wait for the threads of all
 * tasks, tasks that wait or yield have to end, and nothing may start later.
 *
 * The "tasks" are C functions registered under the fingerprint of a synthetic
 * ELF. They make the same system calls as a lifted task.
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint8_t g_guest_mem[1u << 20];
uint8_t* vm_base = g_guest_mem;
uint32_t ppu_vm_size = 0;

#include "../spu_channels.c"
#include "spu_workload.h"

#ifdef _WIN32
static void nap(int ms) { Sleep((DWORD)ms); }
static unsigned long long ms_now(void) { return GetTickCount64(); }
typedef HANDLE thr;
static DWORD WINAPI join_main(LPVOID p);
static thr thr_start(void* p) { return CreateThread(NULL, 0, join_main, p, 0, NULL); }
static void thr_end(thr t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
static void nap(int ms)
{
    struct timespec d = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&d, NULL);
}
static unsigned long long ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000 + (unsigned long long)t.tv_nsec / 1000000;
}
typedef pthread_t thr;
static void* join_main(void* p);
static thr thr_start(void* p) { pthread_t t; pthread_create(&t, NULL, join_main, p); return t; }
static void thr_end(thr t) { pthread_join(t, NULL); }
#endif

void spu_taskset_shutdown(uint32_t ea);
void spu_taskset_join(uint32_t ea);
void spu_taskset_register(uint32_t ea);
int  spu_tasksets_on(uint32_t spurs_ea, uint32_t* out, int max);
void spu_taskset_signal_task(uint32_t ea, uint32_t task);
void spu_taskset_start_pending(uint32_t ea);
extern uint32_t g_ydkj_real_taskset_ea, g_ydkj_real_taskid;

static int g_pass, g_fail;
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

enum { SPURS = 0x1000, TS = 0x4000, TS_B = 0x8000, ELF = 0x20000, ELF_STEP = 0x100, ELF_SIZE = 100 };
enum { T_WAIT, T_BUSY, T_YIELD, T_SHORT, NTASK };

static void be16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint32_t ea, uint32_t v)
{
    for (int i = 0; i < 4; i++) g_guest_mem[ea + i] = (uint8_t)(v >> (24 - 8 * i));
}

static volatile LONG g_started[NTASK], g_resumed[NTASK], g_ended[NTASK];
static volatile int  g_release;
static _Thread_local uint32_t t_ts, t_id;

/* What the task library does: number in r3, taskset and task in the context. */
static void task_syscall(spu_context* ctx, uint32_t num)
{
    const uint32_t v[2] = { t_ts, t_id };
    const int at[2] = { 0x27BC, 0x27D4 };
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 4; i++) ctx->ls[at[k] + i] = (uint8_t)(v[k] >> (24 - 8 * i));
    ctx->gpr[3]._u32[0] = num;
    spu_spurs_taskset_syscall(ctx);
}

/* The taskset a task belongs to: the test runs one per image at a time. */
static uint32_t g_ts_of[NTASK], g_id_of[NTASK];
static void enter(int t) { t_ts = g_ts_of[t]; t_id = g_id_of[t]; InterlockedIncrement(&g_started[t]); }

static void task_wait(spu_context* ctx)
{
    enter(T_WAIT);
    for (;;) {
        task_syscall(ctx, 2);
        InterlockedIncrement(&g_resumed[T_WAIT]);
    }
}
static void task_busy(spu_context* ctx)
{
    enter(T_BUSY);
    while (!g_release) nap(1);
    InterlockedIncrement(&g_ended[T_BUSY]);
    task_syscall(ctx, 0);
}
static void task_yield(spu_context* ctx)
{
    enter(T_YIELD);
    for (;;) { nap(1); task_syscall(ctx, 1); InterlockedIncrement(&g_resumed[T_YIELD]); }
}
static void task_short(spu_context* ctx)
{
    enter(T_SHORT);
    InterlockedIncrement(&g_ended[T_SHORT]);
    task_syscall(ctx, 0);
}

static void make_elf(int t)
{
    uint8_t* e = g_guest_mem + ELF + t * ELF_STEP;
    const uint32_t at = (uint32_t)(e - g_guest_mem);
    memcpy(e, "\177ELF", 4);
    e[4] = 1; e[5] = 2; e[6] = 1;
    be16(e + 0x10, 2); be16(e + 0x12, 23); put32(at + 0x14, 1);
    put32(at + 0x18, 0x3000); put32(at + 0x1C, 52);
    be16(e + 0x28, 52); be16(e + 0x2A, 32); be16(e + 0x2C, 1);
    put32(at + 52, 1); put32(at + 56, 84); put32(at + 60, 0x3000);
    put32(at + 68, 16); put32(at + 72, 16); put32(at + 76, 5); put32(at + 80, 16);
    memset(e + 84, 0x50 + t, 16);
}

/* cellSpursCreateTask, as far as the runtime is concerned. */
static int start(uint32_t ts, uint32_t id, int t)
{
    g_ts_of[t] = ts;
    g_id_of[t] = id;
    g_guest_mem[ts + 0x30 + id / 8] |= (uint8_t)(0x80u >> (id & 7));
    put32(ts + 0x80 + 0x30 * id + 0x14, (uint32_t)(ELF + t * ELF_STEP));
    g_ydkj_real_taskset_ea = ts;
    g_ydkj_real_taskid = id;
    return spu_workload_dispatch_async(g_guest_mem + ELF + t * ELF_STEP, ELF_SIZE, 0);
}
static int enabled(uint32_t ts, uint32_t id) { return (g_guest_mem[ts + 0x30 + id / 8] >> (7 - (id & 7))) & 1; }

static int until(volatile LONG* v, LONG want)
{
    for (int i = 0; i < 3000 && *v < want; i++) nap(1);
    return *v >= want;
}

static volatile LONG g_joined;
#ifdef _WIN32
static DWORD WINAPI join_main(LPVOID p)
#else
static void* join_main(void* p)
#endif
{
    spu_taskset_join((uint32_t)(uintptr_t)p);
    InterlockedIncrement(&g_joined);
    return 0;
}

static void create(uint32_t ts)
{
    memset(g_guest_mem + ts, 0, 0x1900);
    put32(ts + 0x60 + 4, SPURS);
    spu_taskset_register(ts);
}

int main(void)
{
    static const spu_lifted_entry_fn fn[NTASK] = { task_wait, task_busy, task_yield, task_short };
    for (int t = 0; t < NTASK; t++) {
        make_elf(t);
        spu_workload_register_img(spu_workload_fingerprint(g_guest_mem + ELF + t * ELF_STEP, ELF_SIZE),
                                  fn[t], 40 + t, "test task");
    }

    /* Nothing ran and nobody shut it down: no wait. */
    spu_taskset_join(TS);

    for (int round = 0; round < 3; round++) {       /* the same address each time */
        const LONG w = g_started[T_WAIT], b = g_started[T_BUSY], y = g_started[T_YIELD], s = g_started[T_SHORT];
        g_release = 0;
        g_joined = 0;
        create(TS);
        CHECK(start(TS, 0, T_WAIT) && start(TS, 1, T_BUSY) && start(TS, 2, T_YIELD));
        CHECK(until(&g_started[T_WAIT], w + 1) && until(&g_started[T_BUSY], b + 1) && until(&g_started[T_YIELD], y + 1));
        const LONG r = g_resumed[T_WAIT];
        nap(50);
        CHECK(g_resumed[T_WAIT] == r);
        spu_taskset_signal_task(TS, 0);             /* a signal still resumes it */
        CHECK(until(&g_resumed[T_WAIT], r + 1));
        CHECK(until(&g_resumed[T_YIELD], 1));

        thr early = thr_start((void*)(uintptr_t)TS);    /* join first, shutdown later */
        nap(100);
        CHECK(!g_joined);
        nap(50);

        const LONG r2 = g_resumed[T_WAIT];
        const unsigned long long t0 = ms_now();
        spu_taskset_shutdown(TS);
        for (int i = 0; i < 900 && (enabled(TS, 0) || enabled(TS, 2)); i++) nap(1);
        CHECK(!enabled(TS, 0) && !enabled(TS, 2));      /* both have ended */
        CHECK(ms_now() - t0 < 900);                     /* woken, not timed out */
        CHECK(g_resumed[T_WAIT] == r2);                 /* not resumed for it */
        nap(100);
        CHECK(!g_joined && enabled(TS, 1));             /* the busy one holds the join */

        /* No new task, neither from the PPU nor from the taskset's own bits. */
        CHECK(!start(TS, 3, T_SHORT));
        g_guest_mem[TS + 0x20] |= 0x10;
        spu_taskset_start_pending(TS);
        g_release = 1;
        thr_end(early);
        CHECK(g_joined == 1 && g_ended[T_BUSY] == round + 1 && !enabled(TS, 1));
        CHECK(g_started[T_SHORT] == s);
        uint32_t on[4];
        CHECK(spu_tasksets_on(SPURS, on, 4) == 0);      /* forgotten */
        memset(g_guest_mem + TS, 0xCD, 0x1900);         /* the title frees it */
        nap(20);
        CHECK(g_guest_mem[TS + 0x30] == 0xCD && g_guest_mem[TS + 0x70] == 0xCD);
    }

    /* A task that ended by itself, then shutdown and join: at once. */
    create(TS);
    create(TS_B);
    uint32_t on[4];
    CHECK(spu_tasksets_on(SPURS, on, 4) == 2);
    CHECK(start(TS, 0, T_SHORT) && until(&g_ended[T_SHORT], 1));
    const unsigned long long t1 = ms_now();
    spu_taskset_shutdown(TS);
    spu_taskset_join(TS);
    CHECK(ms_now() - t1 < 900);
    CHECK(spu_tasksets_on(SPURS, on, 4) == 1 && on[0] == TS_B);     /* the other one stays */

    /* Shut down and never joined, then a new taskset at the same address. */
    spu_taskset_shutdown(TS_B);
    CHECK(!start(TS_B, 0, T_SHORT));
    create(TS_B);
    CHECK(start(TS_B, 0, T_SHORT) && until(&g_ended[T_SHORT], 2));

    /* A dispatch that fails must not leave a task for the join to wait for. */
    g_ydkj_real_taskset_ea = TS_B;
    g_ydkj_real_taskid = 5;
    CHECK(!spu_workload_dispatch_async(g_guest_mem + SPURS, 64, 0));
    const unsigned long long t2 = ms_now();
    spu_taskset_shutdown(TS_B);
    spu_taskset_join(TS_B);
    CHECK(ms_now() - t2 < 900);

    printf("spurs taskset join: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * The rest of the runtime, stubbed as in test_spurs_job_queue.c. None of it is
 * on the path this test drives.
 * -----------------------------------------------------------------------*/
void ppu_resv_break_store(uint64_t ea)                 { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w)
{
    (void)a; (void)v; (void)w;
}
unsigned long long ps3_ms_now(void)                    { return 0; }
uint32_t g_ww_lo = 0xFFFFFFFFu, g_ww_hi = 0;
int      g_resv_store_active = 0;
uint32_t g_barrier_sync_watch = 0;

void (*g_spurs_kernel_hook)(uint32_t) = 0;
uint32_t g_ydkj_spurs_ctx_ea = 0;
uint32_t g_ydkj_real_spurs_ea = 0;
uint32_t g_ydkj_real_taskset_ea = 0;
uint32_t g_ydkj_real_taskid = 0;
void spurs_ef_set_from_spu(uint32_t ea, uint16_t bits) { (void)ea; (void)bits; }
void ydkj_wake_all_event_flags(void)                   { }
void spurs_pm_build_context(spu_context* c, uint32_t a, uint32_t b, uint32_t d)
{
    (void)c; (void)a; (void)b; (void)d;
}

uint32_t g_spu_image_src_ea, g_spu_image_ls_start, g_spu_image_span;
void spu_thread_publish_ctx(uint32_t tid, void* ctx) { (void)tid; (void)ctx; }
