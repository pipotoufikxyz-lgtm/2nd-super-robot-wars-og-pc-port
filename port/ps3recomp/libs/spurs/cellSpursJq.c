/*
 * ps3recomp - cellSpursJq HLE implementation
 *
 * SPURS Job Queue — manages job submission and tracking.
 *
 * Two sets of calls live here. The id-based ones (cellSpursJobQueuePush, Port2,
 * Wait ...) accept a job and mark it complete without running it. The ones a
 * title really imports (_cellSpursCreateJobQueue, the attribute setters,
 * _cellSpursJobQueuePortPushBody, Shutdown/Join) are at the end of the file and
 * run every job through the lifted SPU images, on one worker thread per queue.
 */

#include "cellSpursJq.h"
#include "../../runtime/ppu/ppu_memory.h"   /* GUEST_PTR, vm_write*: guest EA -> host pointer */
#include <stdio.h>
#include <string.h>

/* Internal state */

typedef struct {
    int in_use;
    u32 maxJobs;
    u32 jobCount;       /* number of pending (not-yet-completed) jobs */
    u32 nextJobId;
    u32 submitCount;    /* total jobs submitted over lifetime */
    u32 completeCount;  /* total jobs completed over lifetime */
    /*
     * Per-job completion ring: tracks the last CELL_SPURS_JQ_MAX_JOBS
     * job IDs that have completed.  Wait/TryWait check this.
     */
    u32 completedIds[CELL_SPURS_JQ_MAX_JOBS];
    u32 completedHead;  /* next write position in the ring */
} JqState;

static JqState s_queues[CELL_SPURS_JQ_MAX_QUEUES];

/* Check whether a job ID has completed in the given queue */
static int jq_is_completed(const JqState* q, CellSpursJobId id)
{
    /* Job ID 0 is invalid / never assigned */
    if (id == 0) return 0;

    for (int i = 0; i < CELL_SPURS_JQ_MAX_JOBS; i++) {
        if (q->completedIds[i] == id)
            return 1;
    }
    return 0;
}

/* Record a job as completed */
static void jq_mark_completed(JqState* q, CellSpursJobId id)
{
    q->completedIds[q->completedHead] = id;
    q->completedHead = (q->completedHead + 1) % CELL_SPURS_JQ_MAX_JOBS;
    q->completeCount++;
    if (q->jobCount > 0)
        q->jobCount--;
}

static int jq_alloc(void)
{
    for (int i = 0; i < CELL_SPURS_JQ_MAX_QUEUES; i++) {
        if (!s_queues[i].in_use) return i;
    }
    return -1;
}

/* API */

s32 cellSpursJobQueueAttributeInitialize(CellSpursJobQueueAttribute* attr)
{
    attr = GUEST_PTR(attr, CellSpursJobQueueAttribute*);
    if (!attr) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    memset(attr, 0, sizeof(*attr));
    attr->maxJobs = 64;
    attr->maxGrab = 1;
    /* Default priority: normal on all SPUs */
    for (int i = 0; i < 8; i++)
        attr->priorities[i] = CELL_SPURS_JQ_PRIORITY_NORMAL;

    return CELL_OK;
}

s32 cellSpursJobQueueAttributeSetMaxGrab(CellSpursJobQueueAttribute* attr, u32 maxGrab)
{
    attr = GUEST_PTR(attr, CellSpursJobQueueAttribute*);
    if (!attr) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;
    attr->maxGrab = maxGrab;
    return CELL_OK;
}

s32 cellSpursCreateJobQueue(void* spurs, CellSpursJobQueue* jq,
                            const CellSpursJobQueueAttribute* attr,
                            void* buffer, u32 bufferSize)
{
    attr = GUEST_PTR(attr, const CellSpursJobQueueAttribute*);
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    (void)spurs; (void)buffer; (void)bufferSize;
    printf("[cellSpursJq] CreateJobQueue()\n");

    if (!jq || !attr) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    int slot = jq_alloc();
    if (slot < 0) return (s32)CELL_SPURS_JQ_ERROR_OUT_OF_MEMORY;

    memset(&s_queues[slot], 0, sizeof(JqState));
    s_queues[slot].in_use = 1;
    s_queues[slot].maxJobs = attr->maxJobs;
    s_queues[slot].jobCount = 0;
    s_queues[slot].nextJobId = 1;
    s_queues[slot].submitCount = 0;
    s_queues[slot].completeCount = 0;
    s_queues[slot].completedHead = 0;

    *jq = (u32)slot;
    return CELL_OK;
}

s32 cellSpursDestroyJobQueue(CellSpursJobQueue* jq)
{
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    if (!jq) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    u32 slot = *jq;
    if (slot >= CELL_SPURS_JQ_MAX_QUEUES || !s_queues[slot].in_use)
        return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    printf("[cellSpursJq] DestroyJobQueue(%u)\n", slot);
    s_queues[slot].in_use = 0;
    return CELL_OK;
}

/* Host-pointer core. cellSpursJobQueuePort2PushSync reads the queue id out of
 * the port into a LOCAL and pushes with its address, so it cannot go through
 * the entry point -- that translates its argument as a guest EA and would
 * resolve a host stack address to a nonsense queue slot. Same shape as
 * cellHttpUtil's escape core. */
static s32 jq_push_host(const u32* jq, const void* job,
                        u32 jobSize, u32 tag, u32* id_ea)
{
    (void)job; (void)jobSize; (void)tag;

    if (!jq) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    u32 slot = *jq;
    if (slot >= CELL_SPURS_JQ_MAX_QUEUES || !s_queues[slot].in_use)
        return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    JqState* q = &s_queues[slot];

    if (q->jobCount >= q->maxJobs)
        return (s32)CELL_SPURS_JQ_ERROR_QUEUE_FULL;

    u32 jobId = q->nextJobId++;
    q->jobCount++;
    q->submitCount++;

    if (id_ea) vm_write32((u32)(uintptr_t)id_ea, jobId);

    /*
     * Job is immediately "complete" since we don't execute SPU code,
     * but we now record completion so Wait/TryWait can track it.
     */
    jq_mark_completed(q, jobId);

    return CELL_OK;
}

s32 cellSpursJobQueuePush(CellSpursJobQueue* jq, const void* job,
                          u32 jobSize, u32 tag, CellSpursJobId* id)
{
    return jq_push_host(GUEST_PTR(jq, const u32*), job, jobSize, tag, id);
}

s32 cellSpursJobQueuePushJob(CellSpursJobQueue* jq, const CellSpursJob256* job,
                             u32 tag, CellSpursJobId* id)
{
    return cellSpursJobQueuePush(jq, job, sizeof(CellSpursJob256), tag, id);
}

s32 cellSpursJobQueuePort2Create(CellSpursJobQueue* jq, CellSpursJobQueuePort* port)
{
    port = GUEST_PTR(port, CellSpursJobQueuePort*);
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    if (!jq || !port) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;
    *port = *jq; /* Port is just a reference to the queue */
    return CELL_OK;
}

s32 cellSpursJobQueuePort2Destroy(CellSpursJobQueuePort* port)
{
    (void)port;
    return CELL_OK;
}

s32 cellSpursJobQueuePort2PushSync(CellSpursJobQueuePort* port,
                                   const void* job, u32 jobSize,
                                   u32 tag, CellSpursJobId* id)
{
    port = GUEST_PTR(port, CellSpursJobQueuePort*);
    if (!port) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;
    CellSpursJobQueue jq = *port;
    return jq_push_host((const u32*)&jq, job, jobSize, tag, id);
}

s32 cellSpursJobQueueSendSignal(CellSpursJobQueue* jq, CellSpursJobId id)
{
    (void)jq; (void)id;
    /* No-op: jobs are already complete */
    return CELL_OK;
}

s32 cellSpursJobQueueWait(CellSpursJobQueue* jq, CellSpursJobId id)
{
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    if (!jq) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    u32 slot = *jq;
    if (slot >= CELL_SPURS_JQ_MAX_QUEUES || !s_queues[slot].in_use)
        return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    const JqState* q = &s_queues[slot];

    /*
     * If no jobs have ever been submitted, treat as an error —
     * nothing can complete if nothing was pushed.
     */
    if (q->submitCount == 0)
        return (s32)CELL_SPURS_JQ_ERROR_JOB_NOT_FOUND;

    if (!jq_is_completed(q, id))
        return (s32)CELL_SPURS_JQ_ERROR_JOB_NOT_FOUND;

    return CELL_OK;
}

s32 cellSpursJobQueueTryWait(CellSpursJobQueue* jq, CellSpursJobId id)
{
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    if (!jq) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    u32 slot = *jq;
    if (slot >= CELL_SPURS_JQ_MAX_QUEUES || !s_queues[slot].in_use)
        return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    const JqState* q = &s_queues[slot];

    /* No jobs submitted yet — return BUSY */
    if (q->submitCount == 0)
        return (s32)CELL_SPURS_JQ_ERROR_BUSY;

    if (!jq_is_completed(q, id))
        return (s32)CELL_SPURS_JQ_ERROR_BUSY;

    return CELL_OK;
}

s32 cellSpursJobQueueGetCount(CellSpursJobQueue* jq, u32* count)
{
    jq = GUEST_PTR(jq, CellSpursJobQueue*);
    if (!jq || !count) return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    u32 slot = *jq;
    if (slot >= CELL_SPURS_JQ_MAX_QUEUES || !s_queues[slot].in_use)
        return (s32)CELL_SPURS_JQ_ERROR_INVALID_ARGUMENT;

    vm_write32((u32)(uintptr_t)count, s_queues[slot].jobCount);
    return CELL_OK;
}

s32 cellSpursJobQueueSemaphoreTryAcquire(CellSpursJobQueue* jq)
{
    (void)jq;
    return CELL_OK;
}

/* =========================================================================
 * The SDK entry points: jobs are executed
 *
 * The inline SDK functions (cellSpursCreateJobQueue..., cellSpursJobQueuePort
 * Push ...) compile down to these. Handles are the guest addresses of the
 * queue and port structures; all state is kept on the host. Pushed descriptors
 * are standard CellSpursJobHeader jobs, so they go through the same launcher
 * as job chain jobs (spu_workload_dispatch_job).
 *
 * One worker per queue runs the jobs in push order. Hardware may overlap jobs
 * on several SPUs but never has to, so FIFO order is a legal schedule.
 * =======================================================================*/

#ifdef _WIN32
#include <windows.h>
typedef SRWLOCK            jq_mutex;
typedef CONDITION_VARIABLE jq_cond;
#define JQ_MUTEX_INIT SRWLOCK_INIT
#define jq_lock(m)    AcquireSRWLockExclusive(m)
#define jq_unlock(m)  ReleaseSRWLockExclusive(m)
#define jq_wait(c, m) SleepConditionVariableSRW((c), (m), INFINITE, 0)
#define jq_wake(c)    WakeAllConditionVariable(c)
#define jq_cond_init(c) InitializeConditionVariable(c)
#else
#include <pthread.h>
typedef pthread_mutex_t jq_mutex;
typedef pthread_cond_t  jq_cond;
#define JQ_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define jq_lock(m)    pthread_mutex_lock(m)
#define jq_unlock(m)  pthread_mutex_unlock(m)
#define jq_wait(c, m) pthread_cond_wait((c), (m))
#define jq_wake(c)    pthread_cond_broadcast(c)
#define jq_cond_init(c) pthread_cond_init((c), NULL)
#endif

extern int  spu_workload_dispatch_job(const uint8_t* image, uint32_t image_size,
                                      uint32_t job_ea, uint32_t job_desc_size);
extern void spurs_job_set_spu_num(uint32_t n);
extern void spurs_job_set_spurs_ea(uint32_t ea);

/* CELL_SPURS_JOB_ERROR_*: the job error class, which job queues share. */
#define JQ_ERROR_INVAL        ((s32)0x80410A02)
#define JQ_ERROR_NOMEM        ((s32)0x80410A04)
#define JQ_ERROR_STAT         ((s32)0x80410A0F)
#define JQ_ERROR_ALIGN        ((s32)0x80410A10)
#define JQ_ERROR_NULL_POINTER ((s32)0x80410A11)

#define JQX_MAX_QUEUES 16
#define JQX_MAX_PORTS  64
#define JQX_MAX_DEPTH  1024

typedef struct { u32 job_ea, size, port_ea; } jqx_job;
typedef struct {
    u32      jq_ea;             /* 0 = free */
    u32      spurs_ea;
    u32      depth;             /* commands the guest buffer holds */
    u32      head, count;       /* ring of waiting jobs */
    int      closing, exited;
    unsigned long long done, missed;
    char     name[32];
    jq_cond  cond;
    jqx_job  ring[JQX_MAX_DEPTH];
} jqx_queue;
typedef struct { u32 port_ea, jq_ea, pending; } jqx_port;

static jq_mutex  s_jqx_lock = JQ_MUTEX_INIT;
static jqx_queue s_jqx[JQX_MAX_QUEUES];
static jqx_port  s_jqx_ports[JQX_MAX_PORTS];

/* The two finders: s_jqx_lock held. */
static jqx_queue* jqx_find(u32 jq_ea)
{
    if (jq_ea)
        for (int i = 0; i < JQX_MAX_QUEUES; i++)
            if (s_jqx[i].jq_ea == jq_ea) return &s_jqx[i];
    return NULL;
}
static jqx_port* jqx_port_find(u32 port_ea)
{
    if (port_ea)
        for (int i = 0; i < JQX_MAX_PORTS; i++)
            if (s_jqx_ports[i].port_ea == port_ea) return &s_jqx_ports[i];
    return NULL;
}

static void jqx_worker(jqx_queue* q)
{
    jq_lock(&s_jqx_lock);
    spurs_job_set_spu_num(0);
    spurs_job_set_spurs_ea(q->spurs_ea);
    for (;;) {
        while (!q->count && !q->closing) jq_wait(&q->cond, &s_jqx_lock);
        if (!q->count) break;                       /* closing and drained */
        jqx_job j = q->ring[q->head];
        q->head = (q->head + 1) % JQX_MAX_DEPTH;
        q->count--;
        jq_wake(&q->cond);                          /* room for a pusher */
        jq_unlock(&s_jqx_lock);

        /* The low word of eaBinary; for a "jobbin2" job the high word is the
         * BSS size, which the launcher reads itself. */
        const u32 ea_bin   = vm_read32(j.job_ea + 4) & ~1u;
        const u32 size_bin = (u32)vm_read16(j.job_ea + 8) << 4;
        const int ran = ea_bin && size_bin &&
            spu_workload_dispatch_job(vm_base + ea_bin, size_bin, j.job_ea, j.size);

        jq_lock(&s_jqx_lock);
        q->done++;
        if (!ran && q->missed++ < 8)
            fprintf(stderr, "[cellSpursJq] \"%s\": job 0x%08X (binary 0x%08X+0x%X) did NOT run\n",
                    q->name, j.job_ea, ea_bin, size_bin);
        jqx_port* p = jqx_port_find(j.port_ea);
        if (p && p->pending) p->pending--;
        jq_wake(&q->cond);
    }
    q->exited = 1;
    jq_wake(&q->cond);
    jq_unlock(&s_jqx_lock);
}

#ifdef _WIN32
static DWORD WINAPI jqx_thread(LPVOID p) { jqx_worker((jqx_queue*)p); return 0; }
#else
static void* jqx_thread(void* p) { jqx_worker((jqx_queue*)p); return NULL; }
#endif

/* Attribute setters. The structure is opaque to the title, and nothing they
 * set changes how this queue runs. */
static s32 jqx_attr(u32 attr_ea) { return attr_ea ? CELL_OK : JQ_ERROR_NULL_POINTER; }

s32 cellSpursJobQueueAttributeSetGrabParameters(u32 attr_ea, u32 a, u32 b)
{ (void)a; (void)b; return jqx_attr(attr_ea); }
s32 cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(u32 attr_ea, u32 size)
{ (void)size; return jqx_attr(attr_ea); }
s32 cellSpursJobQueueAttributeSetSubmitWithEntryLock(u32 attr_ea, u32 on)
{ (void)on; return jqx_attr(attr_ea); }
s32 cellSpursJobQueueAttributeSetDoBusyWaiting(u32 attr_ea, u32 on)
{ (void)on; return jqx_attr(attr_ea); }
s32 cellSpursJobQueueAttributeSetIsHaltOnError(u32 attr_ea, u32 on)
{ (void)on; return jqx_attr(attr_ea); }
s32 cellSpursJobQueueAttributeSetIsJobTypeMemoryCheck(u32 attr_ea, u32 on)
{ (void)on; return jqx_attr(attr_ea); }

/* _cellSpursCreateJobQueue(revision, sdkVersion, spurs, jobQueue, attr, name,
 *   commandBuffer, numCommands, [stack] u32, [stack] priority table). The two
 * stack arguments only shape SPU scheduling and are not read. */
s32 _cellSpursCreateJobQueue(u32 revision, u32 sdk, u32 spurs_ea, u32 jq_ea,
                             u32 attr_ea, u32 name_ea, u32 buffer_ea, u32 num)
{
    if (!spurs_ea || !jq_ea || !attr_ea || !buffer_ea) return JQ_ERROR_NULL_POINTER;
    if ((spurs_ea | jq_ea | buffer_ea) & 127u) return JQ_ERROR_ALIGN;
    if (!num) return JQ_ERROR_INVAL;

    jq_lock(&s_jqx_lock);
    if (jqx_find(jq_ea)) { jq_unlock(&s_jqx_lock); return JQ_ERROR_STAT; }
    jqx_queue* q = NULL;
    for (int i = 0; i < JQX_MAX_QUEUES && !q; i++)
        if (!s_jqx[i].jq_ea) q = &s_jqx[i];
    if (!q) { jq_unlock(&s_jqx_lock); return JQ_ERROR_NOMEM; }
    memset(q, 0, sizeof *q);
    jq_cond_init(&q->cond);
    q->jq_ea    = jq_ea;
    q->spurs_ea = spurs_ea;
    q->depth    = num < JQX_MAX_DEPTH ? num : JQX_MAX_DEPTH;
    for (unsigned i = 0; name_ea && i + 1 < sizeof q->name; i++)
        if (!(q->name[i] = (char)vm_read8(name_ea + i))) break;
    printf("[cellSpursJq] CreateJobQueue rev=%u sdk=0x%X \"%s\" jq=0x%08X spurs=0x%08X depth=%u\n",
           revision, sdk, q->name, jq_ea, spurs_ea, num);

    int ok;
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 4u << 20, jqx_thread, q, 0, NULL);
    ok = th != NULL;
    if (th) CloseHandle(th);
#else
    pthread_t th; pthread_attr_t ta;
    pthread_attr_init(&ta);
    pthread_attr_setstacksize(&ta, (size_t)4u << 20);
    ok = pthread_create(&th, &ta, jqx_thread, q) == 0;
    pthread_attr_destroy(&ta);
    if (ok) pthread_detach(th);
#endif
    if (!ok) q->jq_ea = 0;
    jq_unlock(&s_jqx_lock);
    return ok ? CELL_OK : JQ_ERROR_NOMEM;
}

/* No more jobs are taken; the ones already pushed still run. */
s32 cellSpursShutdownJobQueue(u32 jq_ea)
{
    if (!jq_ea) return JQ_ERROR_NULL_POINTER;
    jq_lock(&s_jqx_lock);
    jqx_queue* q = jqx_find(jq_ea);
    if (q) { q->closing = 1; jq_wake(&q->cond); }
    jq_unlock(&s_jqx_lock);
    return q ? CELL_OK : JQ_ERROR_STAT;
}

s32 cellSpursJoinJobQueue(u32 jq_ea, u32 exit_code_ea)
{
    if (!jq_ea) return JQ_ERROR_NULL_POINTER;
    jq_lock(&s_jqx_lock);
    jqx_queue* q = jqx_find(jq_ea);
    if (!q) { jq_unlock(&s_jqx_lock); return JQ_ERROR_STAT; }
    while (!q->exited) jq_wait(&q->cond, &s_jqx_lock);
    printf("[cellSpursJq] \"%s\" ended: %llu jobs, %llu not run\n", q->name, q->done, q->missed);
    q->jq_ea = 0;
    jq_unlock(&s_jqx_lock);
    if (exit_code_ea) vm_write32(exit_code_ea, 0);
    return CELL_OK;
}

/* The next two return an address, not a status. */
u32 cellSpursJobQueueGetSpurs(u32 jq_ea)
{
    jq_lock(&s_jqx_lock);
    jqx_queue* q = jqx_find(jq_ea);
    const u32 ea = q ? q->spurs_ea : 0;
    jq_unlock(&s_jqx_lock);
    return ea;
}
u32 cellSpursJobQueuePortGetJobQueue(u32 port_ea)
{
    jq_lock(&s_jqx_lock);
    jqx_port* p = jqx_port_find(port_ea);
    const u32 ea = p ? p->jq_ea : 0;
    jq_unlock(&s_jqx_lock);
    return ea;
}

s32 cellSpursJobQueuePortInitialize(u32 port_ea, u32 jq_ea, u32 isMTSafe)
{
    (void)isMTSafe;                     /* every push takes the lock */
    if (!port_ea || !jq_ea) return JQ_ERROR_NULL_POINTER;
    jq_lock(&s_jqx_lock);
    s32 rc = CELL_OK;
    if (!jqx_find(jq_ea)) rc = JQ_ERROR_STAT;
    else {
        jqx_port* p = jqx_port_find(port_ea);
        for (int i = 0; i < JQX_MAX_PORTS && !p; i++)
            if (!s_jqx_ports[i].port_ea) p = &s_jqx_ports[i];
        if (!p) rc = JQ_ERROR_NOMEM;
        else { p->port_ea = port_ea; p->jq_ea = jq_ea; p->pending = 0; }
    }
    jq_unlock(&s_jqx_lock);
    return rc;
}

/* Waits for the port's own jobs, then forgets the port. */
s32 cellSpursJobQueuePortFinalize(u32 port_ea)
{
    if (!port_ea) return JQ_ERROR_NULL_POINTER;
    jq_lock(&s_jqx_lock);
    jqx_port* p = jqx_port_find(port_ea);
    jqx_queue* q = p ? jqx_find(p->jq_ea) : NULL;
    while (q && p->port_ea == port_ea && p->pending && !q->exited)
        jq_wait(&q->cond, &s_jqx_lock);
    if (p && p->port_ea == port_ea) memset(p, 0, sizeof *p);
    jq_unlock(&s_jqx_lock);
    return p ? CELL_OK : JQ_ERROR_STAT;
}

/* _cellSpursJobQueuePortPushBody(port, job, sizeDesc, tag, flags). A full queue
 * blocks the caller: a caller that ignores the result must not lose a job. */
s32 _cellSpursJobQueuePortPushBody(u32 port_ea, u32 job_ea, u32 size, u32 tag, u32 flags)
{
    (void)tag; (void)flags;
    if (!port_ea || !job_ea) return JQ_ERROR_NULL_POINTER;
    if (job_ea & (size == 64 ? 63u : 127u)) return JQ_ERROR_ALIGN;
    if (size != 64 && (!size || (size & 127u) || size > 896)) return JQ_ERROR_INVAL;

    jq_lock(&s_jqx_lock);
    s32 rc = JQ_ERROR_STAT;
    jqx_port* p = jqx_port_find(port_ea);
    jqx_queue* q = p ? jqx_find(p->jq_ea) : NULL;
    while (q && !q->closing && q->count >= q->depth) jq_wait(&q->cond, &s_jqx_lock);
    if (q && !q->closing) {
        jqx_job* j = &q->ring[(q->head + q->count) % JQX_MAX_DEPTH];
        j->job_ea = job_ea; j->size = size; j->port_ea = port_ea;
        q->count++;
        p->pending++;
        jq_wake(&q->cond);
        rc = CELL_OK;
    }
    jq_unlock(&s_jqx_lock);
    return rc;
}
