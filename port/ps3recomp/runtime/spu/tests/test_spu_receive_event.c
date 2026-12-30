/*
 * SPU event queues: sys_spu_thread_bind_queue and the SPU side of
 * sys_spu_thread_receive_event (stop 0x110) / _tryreceive_event (stop 0x111).
 *
 * The real syscall handlers run (lv2_register.c, sys_event.c). The SPU program
 * is a C function in the shape the lifter emits for the SDK's wrapper: write
 * the queue number to SPU_WrOutMbox, stop, read SPU_RdInMbox.
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */
#include "lv2_syscall_table.h"
#include "sys_event.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

uint8_t* vm_base;
/* What a title provides; no code is loaded here. */
const uint64_t function_table[4];
const uint64_t function_table_count = 0;
extern int (*g_spu_lv2_stop_hook)(spu_context*);
void spu_begin_image(int image_id);
void spu_register_function(uint32_t addr, void (*fn)(spu_context*));
void spu_stop(spu_context* ctx);
void spu_wrch(spu_context*, uint32_t, u128);
u128 spu_rdch(spu_context*, uint32_t);

static int g_pass, g_fail;
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define ENTRY   0x848u
#define IMG_EA  0x11000u
#define ARGS_EA 0x12000u
#define ATTR_EA 0x13000u
#define OUT_EA  0x14000u
#define SPUQ    0x01012000u       /* the number the game's sound program uses */

static uint32_t rd32(uint32_t ea)
{
    const uint8_t* p = vm_base + ea;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void wr32(uint32_t ea, uint32_t v)
{
    for (int i = 0; i < 4; i++) vm_base[ea + i] = (uint8_t)(v >> (24 - 8 * i));
}
static int32_t sc(uint32_t num, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    static ppu_context ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.gpr[11] = num;
    ctx.gpr[3] = a; ctx.gpr[4] = b; ctx.gpr[5] = c;
    ctx.gpr[6] = d; ctx.gpr[7] = e; ctx.gpr[8] = f;
    lv2_syscall_dispatch(&g_lv2_syscalls, &ctx);
    return (int32_t)ctx.gpr[3];
}

/* What the program saw */
static volatile LONG s_got, s_sum_ok, s_err, s_returned;
static volatile uint32_t s_last[4], s_try[2];
static volatile uint32_t s_code;             /* 0x110 or 0x111 for the first receive */

static int receive(spu_context* ctx, uint32_t code, uint32_t v[4])
{
    spu_wrch(ctx, SPU_WrOutMbox, spu_splat_u32(SPUQ));
    ctx->stop_code = code; ctx->status = SPU_STATUS_STOPPED_BY_STOP; spu_stop(ctx);
    if (ctx->status != SPU_STATUS_RUNNING) return 0;
    v[0] = spu_rdch(ctx, SPU_RdInMbox)._u32[0];
    if (v[0] == 0)
        for (int i = 1; i < 4; i++) v[i] = spu_rdch(ctx, SPU_RdInMbox)._u32[0];
    return 1;
}

static void program(spu_context* ctx)
{
    uint32_t v[4];
    if (s_code == 0x111u) {                   /* one try on an empty queue first */
        if (!receive(ctx, 0x111u, v)) return;
        s_try[0] = v[0];
        s_try[1] = ctx->rcv_evt_n;            /* an error is one word, no more */
    }
    for (;;) {
        if (!receive(ctx, 0x110u, v)) { InterlockedIncrement(&s_returned); return; }
        if (v[0] != 0) { s_err = (LONG)v[0]; break; }
        for (int i = 0; i < 4; i++) s_last[i] = v[i];
        if (v[1] == 0xFFFFFFFFu) break;       /* asked to end */
        if (v[1] == (uint32_t)s_got && v[2] == v[1] * 3u && v[3] == ~v[1])
            InterlockedIncrement(&s_sum_ok);
        InterlockedIncrement(&s_got);
    }
    spu_wrch(ctx, SPU_WrOutMbox, spu_splat_u32(7));
    ctx->stop_code = 0x102u; ctx->status = SPU_STATUS_STOPPED_BY_STOP; spu_stop(ctx);
}

static uint32_t queue_create(int type)
{
    wr32(ATTR_EA, 1); wr32(ATTR_EA + 4, (uint32_t)type);
    memset(vm_base + ATTR_EA + 8, 0, 8);
    CHECK(sc(SYS_EVENT_QUEUE_CREATE, OUT_EA, ATTR_EA, 0, 0x20, 0, 0) == 0);
    return rd32(OUT_EA);
}
static void group_make(uint32_t* gid, uint32_t* tid)
{
    memset(vm_base + ATTR_EA, 0, 64);
    CHECK(sc(SYS_SPU_THREAD_GROUP_CREATE, OUT_EA, 1, 100, ATTR_EA, 0, 0) == 0);
    *gid = rd32(OUT_EA);
    CHECK(sc(SYS_SPU_THREAD_INITIALIZE, OUT_EA, *gid, 0, IMG_EA, 0, ARGS_EA) == 0);
    *tid = rd32(OUT_EA);
}
static int wait_for(volatile LONG* v, LONG want, int ms)
{
    while (*v < want && ms-- > 0) Sleep(1);
    return *v >= want;
}
static uint32_t s_join_gid;
static DWORD WINAPI join_proc(LPVOID arg)
{
    (void)arg;
    ppu_context c; memset(&c, 0, sizeof c);
    c.gpr[11] = SYS_SPU_THREAD_GROUP_JOIN;
    c.gpr[3] = s_join_gid; c.gpr[4] = OUT_EA + 0x10; c.gpr[5] = OUT_EA + 0x14;
    lv2_syscall_dispatch(&g_lv2_syscalls, &c);
    return 0;
}
static int join(uint32_t gid)                 /* 1 when it came back in time */
{
    s_join_gid = gid;
    HANDLE h = CreateThread(NULL, 0, join_proc, NULL, 0, NULL);
    const int ok = WaitForSingleObject(h, 5000) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ok;
}
static void reset(uint32_t code)
{
    s_got = s_sum_ok = s_err = s_returned = 0;
    s_try[0] = s_try[1] = 0xEEEEEEEEu;
    s_code = code;
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, 1u << 20);
    lv2_register_all_syscalls(&g_lv2_syscalls);
    CHECK(g_spu_lv2_stop_hook != NULL);
    spu_begin_image(7);
    spu_register_function(ENTRY, program);
    wr32(IMG_EA + 4, ENTRY);                  /* no segments */

    uint32_t gid, tid;
    const uint32_t spuq = queue_create(2), ppuq = queue_create(1), other = queue_create(2);

    /* bind: the errors */
    group_make(&gid, &tid);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, 0xDEAD, spuq, SPUQ, 0, 0, 0) == (int32_t)CELL_ESRCH);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, 99, SPUQ, 0, 0, 0) == (int32_t)CELL_ESRCH);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, ppuq, SPUQ, 0, 0, 0) == (int32_t)CELL_EINVAL);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, spuq, SPUQ, 0, 0, 0) == 0);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, other, SPUQ, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, spuq, SPUQ + 1, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(sc(SYS_SPU_THREAD_UNBIND_QUEUE, tid, SPUQ + 1, 0, 0, 0, 0) == (int32_t)CELL_ESRCH);
    CHECK(sc(SYS_SPU_THREAD_UNBIND_QUEUE, tid, SPUQ, 0, 0, 0, 0) == 0);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, spuq, SPUQ, 0, 0, 0) == 0);

    /* The way the game sends: a local port connected to the SPU queue. */
    CHECK(sc(SYS_EVENT_PORT_CREATE, OUT_EA, 1, 0, 0, 0, 0) == 0);
    const uint32_t port = rd32(OUT_EA);
    CHECK(sc(SYS_EVENT_PORT_CONNECT_LOCAL, port, spuq, 0, 0, 0, 0) == 0);

    reset(0x111u);
    CHECK(sc(SYS_SPU_THREAD_GROUP_START, gid, 0, 0, 0, 0, 0) == 0);
    Sleep(100);
    CHECK(s_try[0] == (uint32_t)CELL_EBUSY && s_try[1] == 0);   /* tryreceive: empty */
    CHECK(s_got == 0 && s_err == 0 && s_returned == 0);         /* now it waits */
    for (uint32_t i = 0; i < 2000; i++) {
        int32_t rc;
        while ((rc = sc(SYS_EVENT_PORT_SEND, port, i, i * 3u, (uint32_t)~i, 0, 0)) == (int32_t)CELL_EBUSY)
            Sleep(0);                                            /* queue of 32 is full */
        if (rc != 0) { CHECK(rc == 0); break; }
    }
    CHECK(wait_for(&s_got, 2000, 5000));
    CHECK(s_sum_ok == 2000);                                     /* all, in order, whole */
    CHECK(sc(SYS_EVENT_PORT_SEND, port, 0xFFFFFFFFu, 0x11, 0x22, 0, 0) == 0);
    CHECK(join(gid));
    CHECK(s_last[1] == 0xFFFFFFFFu && s_last[2] == 0x11 && s_last[3] == 0x22);
    CHECK(rd32(OUT_EA + 0x10) == 2);                             /* ALL_THREADS_EXIT */
    CHECK(sc(SYS_SPU_THREAD_GROUP_DESTROY, gid, 0, 0, 0, 0, 0) == 0);

    /* A new thread does not inherit the bindings of the one before it, and a
     * number nobody bound is refused instead of waited on for ever. */
    group_make(&gid, &tid);
    reset(0x110u);
    CHECK(sc(SYS_SPU_THREAD_GROUP_START, gid, 0, 0, 0, 0, 0) == 0);
    CHECK(join(gid));
    CHECK((uint32_t)s_err == (uint32_t)CELL_EINVAL);
    CHECK(sc(SYS_SPU_THREAD_GROUP_DESTROY, gid, 0, 0, 0, 0, 0) == 0);

    /* Terminating the group ends a thread that waits. */
    group_make(&gid, &tid);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, spuq, SPUQ, 0, 0, 0) == 0);
    reset(0x110u);
    CHECK(sc(SYS_SPU_THREAD_GROUP_START, gid, 0, 0, 0, 0, 0) == 0);
    Sleep(50);
    CHECK(s_err == 0 && s_got == 0);
    CHECK(sc(SYS_SPU_THREAD_GROUP_TERMINATE, gid, 5, 0, 0, 0, 0) == 0);
    CHECK(join(gid));
    CHECK(rd32(OUT_EA + 0x10) == 4 && rd32(OUT_EA + 0x14) == 5); /* TERMINATED, 5 */
    CHECK(sc(SYS_SPU_THREAD_GROUP_DESTROY, gid, 0, 0, 0, 0, 0) == 0);
    CHECK(s_err == 0 && s_got == 0);                             /* it never saw an answer */

    /* Destroying the queue by force wakes the thread with CELL_ECANCELED. */
    group_make(&gid, &tid);
    CHECK(sc(SYS_SPU_THREAD_BIND_QUEUE, tid, other, SPUQ, 0, 0, 0) == 0);
    reset(0x110u);
    CHECK(sc(SYS_SPU_THREAD_GROUP_START, gid, 0, 0, 0, 0, 0) == 0);
    Sleep(50);
    CHECK(sc(SYS_EVENT_QUEUE_DESTROY, other, 0, 0, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(sc(SYS_EVENT_QUEUE_DESTROY, other, 1, 0, 0, 0, 0) == 0);
    CHECK(join(gid));
    CHECK((uint32_t)s_err == (uint32_t)CELL_ECANCELED);
    CHECK(sc(SYS_SPU_THREAD_GROUP_DESTROY, gid, 0, 0, 0, 0, 0) == 0);

    printf("spu receive_event: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
