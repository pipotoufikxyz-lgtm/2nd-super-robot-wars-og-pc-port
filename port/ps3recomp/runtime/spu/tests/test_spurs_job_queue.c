/*
 * cellSpursJq: jobs pushed to a job queue port run through the lifted SPU
 * images (libs/spurs/cellSpursJq.c + runtime/spu/spurs_job.c).
 *
 * The "job" is a C function registered under the fingerprint of a synthetic
 * binary. The descriptor is what the SDK writes for a "jobbin2" job: the first
 * word is the size of the BSS in quadwords, the second the address of the
 * binary, and jobType is 0x04. The binary carries the "JOBCRT Ver14" mark, so
 * the launcher must hand it the kernel words that crt reads.
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_guest_mem[1u << 20];
uint8_t* vm_base = g_guest_mem;
uint32_t ppu_vm_size = 0;

#include "../spu_channels.c"
#include "spu_workload.h"
#include "../../../libs/spurs/cellSpursJq.h"

s32 cellSpursJobQueueAttributeSetGrabParameters(u32, u32, u32);
s32 _cellSpursCreateJobQueue(u32, u32, u32, u32, u32, u32, u32, u32);
s32 cellSpursShutdownJobQueue(u32);
s32 cellSpursJoinJobQueue(u32, u32);
u32 cellSpursJobQueueGetSpurs(u32);
u32 cellSpursJobQueuePortGetJobQueue(u32);
s32 cellSpursJobQueuePortInitialize(u32, u32, u32);
s32 cellSpursJobQueuePortFinalize(u32);
s32 _cellSpursJobQueuePortPushBody(u32, u32, u32, u32, u32);

static int g_pass, g_fail;
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define SPURS_EA 0x00001000u
#define ATTR_EA  0x00003000u
#define NAME_EA  0x00003800u
#define EXIT_EA  0x00003900u
#define JQ_EA    0x00004000u
#define PORT_EA  0x00005000u
#define BUF_EA   0x00006000u
#define BIN_EA   0x00010000u
#define IN_EA    0x00020000u
#define JOBS_EA  0x00030000u
#define BIN_SIZE 0x7F0u
#define BSS_SIZE 0xBF0u        /* binary + BSS = 0x13E0 -> ioBuffer at 0x1400 */
#define NJOBS    64

static void put32(uint32_t ea, uint32_t v)
{
    for (int i = 0; i < 4; i++) g_guest_mem[ea + i] = (uint8_t)(v >> (24 - 8 * i));
}
static uint32_t rd32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int      g_order[NJOBS + 4], g_runs;
static uint32_t g_io, g_iface, g_spurs, g_param;

static void job_entry(spu_context* ctx)
{
    const uint8_t* jc = ctx->ls + ctx->gpr[3]._u32[0];
    const uint8_t* jd = ctx->ls + ctx->gpr[4]._u32[0];
    g_io    = rd32(jc);
    g_iface = rd32(jc + 0x14) & 0x0FFFFFFFu;
    g_spurs = rd32(ctx->ls + 0x1C4);
    g_param = rd32(ctx->ls + g_io);                /* first DMA'd input word */
    if (g_runs < NJOBS + 4) g_order[g_runs] = (int)rd32(jd + 0x38);
    g_runs++;
}

static uint32_t make_job(int i)
{
    const uint32_t ea = JOBS_EA + (uint32_t)i * 256u;
    put32(ea + 0x00, BSS_SIZE >> 4);
    put32(ea + 0x04, BIN_EA);
    put32(ea + 0x08, ((BIN_SIZE >> 4) << 16) | 8u);  /* sizeBinary, sizeDmaList */
    put32(ea + 0x10, 1);                             /* useInOutBuffer */
    put32(ea + 0x14, 0x400);                         /* sizeInOrInOut */
    put32(ea + 0x1C, 0x100u << 16);                  /* sizeStack */
    put32(ea + 0x2C, 0x04000000);                    /* jobType: jobbin2 */
    put32(ea + 0x30, 0x80);                          /* DMA entry */
    put32(ea + 0x34, IN_EA);
    put32(ea + 0x38, (uint32_t)i);
    return ea;
}

int main(void)
{
    memcpy(g_guest_mem + BIN_EA + 0x30, "JOBCRT Ver14", 12);
    put32(BIN_EA, 0x12345678);
    put32(IN_EA, 0xCAFEF00D);
    memcpy(g_guest_mem + NAME_EA, "TestQueue", 10);
    spu_workload_register_img(spu_workload_fingerprint(g_guest_mem + BIN_EA, BIN_SIZE),
                              job_entry, 7, "test job");

    CHECK(cellSpursJobQueueAttributeInitialize((CellSpursJobQueueAttribute*)(uintptr_t)ATTR_EA) == 0);
    CHECK(cellSpursJobQueueAttributeSetGrabParameters(ATTR_EA, 0xFF, 4) == 0);
    CHECK(cellSpursJobQueuePortInitialize(PORT_EA, JQ_EA, 1) < 0);      /* no queue yet */
    CHECK(_cellSpursCreateJobQueue(2, 0x330000, SPURS_EA, JQ_EA, ATTR_EA, NAME_EA, BUF_EA, 16) == 0);
    CHECK(_cellSpursCreateJobQueue(2, 0x330000, SPURS_EA, JQ_EA, ATTR_EA, NAME_EA, BUF_EA, 16) < 0);
    CHECK(cellSpursJobQueuePortInitialize(PORT_EA, JQ_EA, 1) == 0);
    CHECK(cellSpursJobQueuePortGetJobQueue(PORT_EA) == JQ_EA);
    CHECK(cellSpursJobQueueGetSpurs(JQ_EA) == SPURS_EA);

    /* Four times the queue's depth: the pusher waits, nothing is lost. */
    for (int i = 0; i < NJOBS; i++)
        CHECK(_cellSpursJobQueuePortPushBody(PORT_EA, make_job(i), 0x100, 0, 1) == 0);
    CHECK(cellSpursJobQueuePortFinalize(PORT_EA) == 0);                 /* waits for them */
    CHECK(g_runs == NJOBS);
    int in_order = 1;
    for (int i = 0; i < NJOBS; i++) if (g_order[i] != i) in_order = 0;
    CHECK(in_order);
    CHECK(g_io == 0x1400);          /* behind the BSS, not on top of it */
    CHECK(g_iface != 0);            /* Ver14 crt: refuses to run on 0 */
    CHECK(g_spurs == SPURS_EA);
    CHECK(g_param == 0xCAFEF00D);
    CHECK(_cellSpursJobQueuePortPushBody(PORT_EA, make_job(0), 0x100, 0, 1) < 0);

    /* Jobs already pushed at Shutdown still run; later ones are refused. */
    CHECK(cellSpursJobQueuePortInitialize(PORT_EA, JQ_EA, 1) == 0);
    CHECK(_cellSpursJobQueuePortPushBody(PORT_EA, make_job(1), 0x100, 0, 1) == 0);
    CHECK(cellSpursShutdownJobQueue(JQ_EA) == 0);
    CHECK(_cellSpursJobQueuePortPushBody(PORT_EA, make_job(2), 0x100, 0, 1) < 0);
    put32(EXIT_EA, 0xFFFFFFFF);
    CHECK(cellSpursJoinJobQueue(JQ_EA, EXIT_EA) == 0);
    CHECK(rd32(g_guest_mem + EXIT_EA) == 0);
    CHECK(g_runs == NJOBS + 1);
    CHECK(cellSpursJobQueueGetSpurs(JQ_EA) == 0);

    printf("spurs job queue: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
/* ---------------------------------------------------------------------------
 * The runtime beyond the job runner and the SPU channel layer, stubbed as in
 * test_spu_taskset_wake.c. None of it is on the path this test drives.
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
