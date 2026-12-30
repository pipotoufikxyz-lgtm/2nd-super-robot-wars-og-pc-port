/*
 * ps3recomp - sceNpTrophy HLE implementation
 *
 * The set (count, grades, texts, icons) is read from the title's own
 * TROPDIR/<commId>_<num>/TROPHY.TRP. Unlocked trophies are saved to a JSON file
 * at gamedata/trophies/{commId}.json, which also stands for "installed".
 *
 * JSON format (hand-written, no external dependency):
 * { "trophies": [ { "id": N, "timestamp": T }, ... ] }
 */

#include "sceNpTrophy.h"
#include "../system/cellSysutil.h"
#include "../filesystem/cellFs.h"
#include "ps3emu/guest_call.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include "../../runtime/ppu/ppu_memory.h"   /* vm_base (guest mem) */
#include "ps3emu/endian.h"                   /* ps3_bswap64 -- guest is big-endian */
#include "../guest_struct.h"   /* GUEST_EA, guest_struct_load/store */
/* HLE args arrive as guest effective addresses; translate before deref. */
#define GUEST_PTR(p, T) ((T)((p) ? (void*)(vm_base + (uint32_t)(uintptr_t)(p)) : (void*)0))

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir_p(path) _mkdir(path)
#define PATH_SEP '\\'
#else
#include <sys/stat.h>
#include <unistd.h>
#define mkdir_p(path) mkdir(path, 0755)
#define PATH_SEP '/'
#endif

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

static int s_trophy_initialized = 0;

/* Every refused call says so: a title that ignores the error is then visible. */
#define FAIL(err) trophy_fail(__func__, #err, (s32)SCE_NP_TROPHY_ERROR_##err)
static s32 trophy_fail(const char* func, const char* name, s32 err)
{
    printf("[sceNpTrophy] %s refused: %s (0x%08X)\n", func, name, (u32)err);
    return err;
}

/* Disk space reported when the title's TROPHY.TRP cannot be read. */
#define TROPHY_PACK_SIZE ((u64)(1024 * 1024))

/* CellRtcTick: microseconds since year 1. */
#define UNIX_EPOCH_TICK 62135596800000000ull
static char s_storage_path[512] = "gamedata/trophies";
static int  s_storage_path_set = 0;

/* $PS3_GAMEDATA_ROOT (see cellSaveData.c) moves the default next to the saves;
 * an explicit sceNpTrophySetStoragePath still wins. */
static void trophy_adopt_gamedata_root(void)
{
    static int s_done = 0;
    if (s_done || s_storage_path_set) return;
    s_done = 1;
    const char* env = getenv("PS3_GAMEDATA_ROOT");
    if (env && *env)
        snprintf(s_storage_path, sizeof(s_storage_path), "%s/trophies", env);
}

/* The title's trophy set. */
typedef struct {
    int  present, hidden;
    u32  grade;
    s32  platinum;              /* the platinum this one counts toward, or -1 */
    char name[SCE_NP_TROPHY_NAME_MAX_SIZE];
    char detail[SCE_NP_TROPHY_DESC_MAX_SIZE];
} TrophyDef;

typedef struct {
    char      path[1024];       /* host path of the pack */
    u64       space;
    char      title[SCE_NP_TROPHY_GAME_TITLE_MAX_SIZE];
    char      detail[SCE_NP_TROPHY_GAME_DESC_MAX_SIZE];
    u32       count;            /* highest id + 1 */
    TrophyDef def[SCE_NP_TROPHY_MAX_NUM_TROPHIES];
} TrophySet;

/* Per-context data */
typedef struct {
    int                      in_use;
    int                      registered;
    SceNpCommunicationId     commId;
    u8                       unlocked[SCE_NP_TROPHY_MAX_NUM_TROPHIES];
    u64                      unlock_time[SCE_NP_TROPHY_MAX_NUM_TROPHIES];
    u32                      total_trophies;
    TrophySet*               set;       /* NULL: no usable TROPHY.TRP */
} TrophyContext;

typedef struct {
    int in_use, aborted;
} TrophyHandle;

/* ID zero is the firmware invalid sentinel; retain all four usable slots. */
static TrophyContext s_contexts[SCE_NP_TROPHY_MAX_CONTEXTS + 1];
static TrophyHandle  s_handles[SCE_NP_TROPHY_MAX_HANDLES + 1];

/* ---------------------------------------------------------------------------
 * Persistent storage helpers
 * -----------------------------------------------------------------------*/

static void trophy_ensure_dir(void)
{
    char tmp[512];
    char* p;

    trophy_adopt_gamedata_root();
    strncpy(tmp, s_storage_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';

    /* Create directories recursively */
    for (p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            *p = '\0';
            mkdir_p(tmp);
            *p = PATH_SEP;
        }
    }
    mkdir_p(tmp);
}

static void trophy_get_filepath(const SceNpCommunicationId* commId,
                                 char* buf, size_t bufsize)
{
    trophy_adopt_gamedata_root();
    snprintf(buf, bufsize, "%s/%.9s.json", s_storage_path, commId->data);
}

static void trophy_save(TrophyContext* ctx)
{
    char filepath[1024];
    FILE* fp;
    int first = 1;

    trophy_ensure_dir();
    trophy_get_filepath(&ctx->commId, filepath, sizeof(filepath));

    fp = fopen(filepath, "w");
    if (!fp) {
        printf("[sceNpTrophy] WARNING: Could not save trophies to %s\n",
               filepath);
        return;
    }

    fprintf(fp, "{\n  \"trophies\": [");
    for (u32 i = 0; i < ctx->total_trophies; i++) {
        if (ctx->unlocked[i]) {
            if (!first) fprintf(fp, ",");
            fprintf(fp, "\n    { \"id\": %u, \"timestamp\": %llu }",
                    i, (unsigned long long)ctx->unlock_time[i]);
            first = 0;
        }
    }
    fprintf(fp, "\n  ]\n}\n");
    fclose(fp);
}

static void trophy_load(TrophyContext* ctx)
{
    char filepath[1024];
    FILE* fp;
    char line[256];

    trophy_get_filepath(&ctx->commId, filepath, sizeof(filepath));

    fp = fopen(filepath, "r");
    if (!fp)
        return; /* no saved data, all locked */

    /*
     * Simple JSON parser -- look for "id": N and "timestamp": T patterns.
     * This avoids any external JSON library dependency.
     */
    while (fgets(line, sizeof(line), fp)) {
        const char* id_pos = strstr(line, "\"id\":");
        if (id_pos) {
            u32 tid = 0;
            u64 ts = 0;
            const char* ts_pos;

            if (sscanf(id_pos, "\"id\": %u", &tid) == 1 &&
                tid < SCE_NP_TROPHY_MAX_NUM_TROPHIES) {
                ts_pos = strstr(line, "\"timestamp\":");
                if (ts_pos)
                    sscanf(ts_pos, "\"timestamp\": %llu",
                           (unsigned long long*)&ts);
                if (ts < UNIX_EPOCH_TICK)       /* older files: Unix seconds */
                    ts = ts * 1000000u + UNIX_EPOCH_TICK;
                ctx->unlocked[tid] = 1;
                ctx->unlock_time[tid] = ts;
            }
        }
    }
    fclose(fp);

    printf("[sceNpTrophy] Loaded trophy data from %s\n", filepath);
}

/* The saved file doubles as the installed trophy set: firmware installs the
 * set on the first sceNpTrophyRegisterContext and it stays installed. */
static int trophy_installed(const TrophyContext* ctx)
{
    char filepath[1024];
    FILE* fp;

    trophy_get_filepath(&ctx->commId, filepath, sizeof(filepath));
    fp = fopen(filepath, "r");
    if (!fp) return 0;
    fclose(fp);
    return 1;
}

static u32 trophy_count_unlocked(TrophyContext* ctx)
{
    u32 count = 0;
    for (u32 i = 0; i < ctx->total_trophies; i++)
        if (ctx->unlocked[i]) count++;
    return count;
}

/* ---------------------------------------------------------------------------
 * TROPHY.TRP: a 64-byte header, 64-byte entries { name[32], u64 offset, u64
 * size }, then the files. TROP.SFM is the XML with texts, TROPCONF.SFM the
 * one without. The per-language TROP_nn.SFM is not looked at.
 * -----------------------------------------------------------------------*/

static u64 rd_be(const u8* p, int n)
{
    u64 v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

/* A file of the pack in malloc'ed memory, NUL added. */
static u8* trp_file(const TrophySet* set, const char* name, u32* size)
{
    u8 h[64], *data = NULL;
    FILE* f = fopen(set->path, "rb");
    if (!f) return NULL;
    if (fread(h, 1, 64, f) == 64) {
        const u32 n = (u32)rd_be(h + 16, 4);
        const u64 file_size = rd_be(h + 8, 8);
        for (u32 i = 0; i < n; i++) {
            if (fseek(f, 64 + (long)i * 64, SEEK_SET) || fread(h, 1, 64, f) != 64) break;
            if (strncmp((const char*)h, name, 32) != 0) continue;
            const u64 off = rd_be(h + 32, 8), len = rd_be(h + 40, 8);
            if (off > file_size || len > file_size - off || file_size > 0x7FFFFFFF) break;
            data = (u8*)malloc((size_t)len + 1);
            if (data && (fseek(f, (long)off, SEEK_SET) || fread(data, 1, (size_t)len, f) != len)) {
                free(data);
                data = NULL;
            }
            if (data) {
                data[len] = 0;
                *size = (u32)len;
            }
            break;
        }
    }
    fclose(f);
    return data;
}

/* The text between two places, entities decoded, cut to fit. */
static void xml_text(char* dst, size_t cap, const char* a, const char* end)
{
    static const struct { const char* s; char c; } ent[] = {
        { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' } };
    size_t n = 0;
    while (a < end && n + 1 < cap) {
        char c = *a++;
        if (c == '&')
            for (size_t i = 0; i < sizeof(ent) / sizeof(ent[0]); i++) {
                const size_t l = strlen(ent[i].s);
                if ((size_t)(end - a) + 1 >= l && !memcmp(a - 1, ent[i].s, l)) {
                    c = ent[i].c;
                    a += l - 1;
                    break;
                }
            }
        dst[n++] = c;
    }
    dst[n] = 0;
}

static const char* find_in(const char* a, const char* end, const char* what)
{
    const char* p = strstr(a, what);
    return p && p < end ? p : NULL;
}

/* <tag>text</tag> inside [a, end) */
static void xml_element(char* dst, size_t cap, const char* a, const char* end, const char* tag)
{
    char open[32], close[32];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char* s = find_in(a, end, open);
    const char* e = s ? find_in(s, end, close) : NULL;
    if (e) xml_text(dst, cap, s + strlen(open), e);
}

/* The value of an attribute (name given as ` id="`), or "" */
static const char* xml_attr(const char* a, const char* end, const char* what)
{
    const char* p = find_in(a, end, what);
    return p ? p + strlen(what) : "";
}

static void trophy_parse(TrophySet* set, const char* xml)
{
    const char* end = xml + strlen(xml);
    xml_element(set->title, sizeof(set->title), xml, end, "title-name");
    xml_element(set->detail, sizeof(set->detail), xml, end, "title-detail");
    for (const char* t = xml; (t = strstr(t, "<trophy ")) != NULL;) {
        const char* gt = strchr(t, '>');
        if (!gt) break;
        const char* stop = gt;
        if (gt[-1] != '/') {
            stop = strstr(gt, "</trophy>");
            if (!stop) break;
        }
        const char* idp = xml_attr(t, gt, " id=\"");
        const int id = *idp ? atoi(idp) : -1;
        if (id >= 0 && id < SCE_NP_TROPHY_MAX_NUM_TROPHIES) {
            TrophyDef* d = &set->def[id];
            const char* pid = xml_attr(t, gt, " pid=\"");
            d->present = 1;
            d->hidden = *xml_attr(t, gt, " hidden=\"") == 'y';
            d->platinum = *pid ? atoi(pid) : -1;
            switch (*xml_attr(t, gt, " ttype=\"")) {
            case 'P': d->grade = SCE_NP_TROPHY_GRADE_PLATINUM; break;
            case 'G': d->grade = SCE_NP_TROPHY_GRADE_GOLD;     break;
            case 'S': d->grade = SCE_NP_TROPHY_GRADE_SILVER;   break;
            case 'B': d->grade = SCE_NP_TROPHY_GRADE_BRONZE;   break;
            }
            xml_element(d->name, sizeof(d->name), gt, stop, "name");
            xml_element(d->detail, sizeof(d->detail), gt, stop, "detail");
            if ((u32)id >= set->count) set->count = (u32)id + 1;
        }
        t = stop;
    }
}

static TrophySet* trophy_load_set(const SceNpCommunicationId* id)
{
    static const char* const dirs[] = { "/dev_bdvd/PS3_GAME", "/app_home/.." };
    TrophySet* set = (TrophySet*)calloc(1, sizeof(*set));
    if (!set) return NULL;
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        char guest[128];
        u8 h[64];
        snprintf(guest, sizeof(guest), "%s/TROPDIR/%.9s_%02u/TROPHY.TRP", dirs[i], id->data, id->num);
        if (cellfs_translate_path(guest, set->path, sizeof(set->path)) != 0) continue;
        FILE* f = fopen(set->path, "rb");
        if (!f) continue;
        const int ok = fread(h, 1, 64, f) == 64 && rd_be(h, 4) == 0xDCA24D00u;
        fclose(f);
        if (!ok) continue;
        const u64 size = rd_be(h + 8, 8), table = 64 + rd_be(h + 16, 4) * rd_be(h + 20, 4);
        set->space = size > table ? size - table : 0;

        u32 len;
        u8* xml = trp_file(set, "TROP.SFM", &len);
        if (!xml) xml = trp_file(set, "TROPCONF.SFM", &len);
        if (xml) {
            trophy_parse(set, (const char*)xml);
            free(xml);
        }
        if (set->count) {
            printf("[sceNpTrophy] %s: %u trophies\n", guest, set->count);
            return set;
        }
        printf("[sceNpTrophy] %s: no trophy list in it\n", guest);
    }
    printf("[sceNpTrophy] WARNING: no TROPHY.TRP for %.9s_%02u; names and grades are made up\n",
           id->data, id->num);
    free(set);
    return NULL;
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

/* The checks every call on a context and handle starts with. */
#define CHECK_CONTEXT(context) do { \
    if (!s_trophy_initialized) return FAIL(NOT_INITIALIZED); \
    if ((context) <= 0 || (context) > SCE_NP_TROPHY_MAX_CONTEXTS) return FAIL(INVALID_ARGUMENT); \
    if (!s_contexts[context].in_use) return FAIL(UNKNOWN_CONTEXT); \
} while (0)
#define CHECK_HANDLE(handle) do { \
    if ((handle) <= 0 || (handle) > SCE_NP_TROPHY_MAX_HANDLES) return FAIL(INVALID_ARGUMENT); \
    if (!s_handles[handle].in_use) return FAIL(UNKNOWN_HANDLE); \
    if (s_handles[handle].aborted) return FAIL(ABORT); \
} while (0)
#define CHECK_REGISTERED(context) do { \
    if (!s_contexts[context].registered) return FAIL(CONTEXT_NOT_REGISTERED); \
} while (0)

static int trophy_valid(const TrophyContext* c, SceNpTrophyId id)
{
    return id >= 0 && (u32)id < c->total_trophies && (!c->set || c->set->def[id].present);
}

static u32 trophy_grade(const TrophyContext* c, u32 id)
{
    return c->set ? c->set->def[id].grade : SCE_NP_TROPHY_GRADE_BRONZE;
}

static void trophy_drop(TrophyContext* c)
{
    free(c->set);
    memset(c, 0, sizeof(*c));
}

void sceNpTrophySetStoragePath(const char* path)
{
    path = GUEST_PTR(path, const char*);
    if (path) {
        strncpy(s_storage_path, path, sizeof(s_storage_path) - 1);
        s_storage_path[sizeof(s_storage_path) - 1] = '\0';
        s_storage_path_set = 1;
    }
}

s32 sceNpTrophyInit(void* poolPtr, u32 poolSize, u32 containerId, u64 options)
{
    (void)poolPtr; (void)poolSize; (void)containerId; (void)options;

    printf("[sceNpTrophy] Init()\n");
    if (s_trophy_initialized) return FAIL(ALREADY_INITIALIZED);

    memset(s_contexts, 0, sizeof(s_contexts));
    memset(s_handles, 0, sizeof(s_handles));
    s_trophy_initialized = 1;
    return CELL_OK;
}

s32 sceNpTrophyTerm(void)
{
    printf("[sceNpTrophy] Term()\n");
    if (!s_trophy_initialized) return FAIL(NOT_INITIALIZED);

    for (int i = 1; i <= SCE_NP_TROPHY_MAX_CONTEXTS; i++) {
        if (s_contexts[i].in_use && s_contexts[i].registered)
            trophy_save(&s_contexts[i]);
        trophy_drop(&s_contexts[i]);
    }
    memset(s_handles, 0, sizeof(s_handles));
    s_trophy_initialized = 0;
    return CELL_OK;
}

s32 sceNpTrophyCreateContext(SceNpTrophyContext* context,
                             const SceNpCommunicationId* commId,
                             const SceNpCommunicationSignature* commSign,
                             u64 options)
{
    (void)commSign; (void)options;

    if (!s_trophy_initialized) return FAIL(NOT_INITIALIZED);
    if (!context || !commId) return FAIL(INVALID_ARGUMENT);
    const SceNpCommunicationId* id = GUEST_PTR(commId, const SceNpCommunicationId*);
    if (id->num > 99) return FAIL(INVALID_NP_COMM_ID);

    for (s32 i = 1; i <= SCE_NP_TROPHY_MAX_CONTEXTS; i++) {
        TrophyContext* c = &s_contexts[i];
        if (c->in_use) continue;
        memset(c, 0, sizeof(*c));
        c->in_use = 1;
        c->commId = *id;
        c->set = trophy_load_set(id);
        c->total_trophies = c->set ? c->set->count : SCE_NP_TROPHY_MAX_NUM_TROPHIES;
        vm_write32(GUEST_EA(context), (u32)i);
        printf("[sceNpTrophy] CreateContext(commId=\"%.9s_%02u\") -> ctx=%d\n", id->data, id->num, i);
        return CELL_OK;
    }
    return FAIL(EXCEEDS_MAX);
}

s32 sceNpTrophyDestroyContext(SceNpTrophyContext context)
{
    CHECK_CONTEXT(context);
    if (s_contexts[context].registered)
        trophy_save(&s_contexts[context]);
    trophy_drop(&s_contexts[context]);
    printf("[sceNpTrophy] DestroyContext(ctx=%d)\n", context);
    return CELL_OK;
}

s32 sceNpTrophyCreateHandle(SceNpTrophyHandle* handle)
{
    if (!s_trophy_initialized) return FAIL(NOT_INITIALIZED);
    if (!handle) return FAIL(INVALID_ARGUMENT);

    for (s32 i = 1; i <= SCE_NP_TROPHY_MAX_HANDLES; i++) {
        if (!s_handles[i].in_use) {
            s_handles[i].in_use = 1;
            s_handles[i].aborted = 0;
            vm_write32(GUEST_EA(handle), (u32)i);
            printf("[sceNpTrophy] CreateHandle() -> handle=%d\n", i);
            return CELL_OK;
        }
    }
    return FAIL(EXCEEDS_MAX);
}

s32 sceNpTrophyDestroyHandle(SceNpTrophyHandle handle)
{
    if (handle <= 0 || handle > SCE_NP_TROPHY_MAX_HANDLES) return FAIL(INVALID_ARGUMENT);
    if (!s_handles[handle].in_use) return FAIL(UNKNOWN_HANDLE);
    s_handles[handle].in_use = 0;
    printf("[sceNpTrophy] DestroyHandle(handle=%d)\n", handle);
    return CELL_OK;
}

/* An aborted handle refuses every later call. */
s32 sceNpTrophyAbortHandle(SceNpTrophyHandle handle)
{
    if (handle <= 0 || handle > SCE_NP_TROPHY_MAX_HANDLES) return FAIL(INVALID_ARGUMENT);
    if (!s_handles[handle].in_use) return FAIL(UNKNOWN_HANDLE);
    s_handles[handle].aborted = 1;
    printf("[sceNpTrophy] AbortHandle(handle=%d)\n", handle);
    return CELL_OK;
}

/* There is no unlock sound to set the level of. */
s32 sceNpTrophySetSoundLevel(SceNpTrophyContext context, SceNpTrophyHandle handle,
                             u32 level, u64 options)
{
    if (level < 20 || level > 100) return FAIL(INVALID_ARGUMENT);
    if (options) return FAIL(NOT_SUPPORTED);
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    return CELL_OK;
}

s32 sceNpTrophyRegisterContext(SceNpTrophyContext context,
                               SceNpTrophyHandle handle,
                               u32 statusCb,
                               u32 arg,
                               u64 options)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    if (!statusCb) return FAIL(INVALID_ARGUMENT);
    if (options > 1) return FAIL(NOT_SUPPORTED);
    if (!g_ps3_guest_caller) return FAIL(UNKNOWN);

    TrophyContext* c = &s_contexts[context];
    const int installed = trophy_installed(c);
    printf("[sceNpTrophy] RegisterContext(ctx=%d, handle=%d, statusCb=0x%08X, arg=0x%08X): "
           "set %s\n", context, handle, statusCb, arg, installed ? "installed" : "not installed yet");

    /* The first status is a question, asked during the call: may the set be
     * installed? The runner's hook does not hand back the callback's answer,
     * so a title that refuses is not noticed. */
    g_ps3_guest_caller(statusCb, (u32)context,
                       installed ? SCE_NP_TROPHY_STATUS_INSTALLED : SCE_NP_TROPHY_STATUS_NOT_INSTALLED,
                       0, 0, arg, 0, 0, 0);
    /* The callback may have ended all of it. */
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);

    trophy_load(c);
    c->registered = 1;
    /* Registration installs the set; record it so the next boot's
     * sceNpTrophyGetRequiredDiskSpace reports nothing left to install. */
    if (!installed) trophy_save(c);

    /* The rest arrives through sysutil polling. Titles add up a progress bar
     * from the last event of each phase, so send those; the ones in between
     * are left out. */
    const u32 last = c->total_trophies ? c->total_trophies - 1 : 0;
    const u32 events[4][2] = {
        { SCE_NP_TROPHY_STATUS_PROCESSING_SETUP, 3 },
        { SCE_NP_TROPHY_STATUS_PROCESSING_PROGRESS, last },
        { SCE_NP_TROPHY_STATUS_PROCESSING_FINALIZE, (last > 9 ? last : 9) - 5 },
        { SCE_NP_TROPHY_STATUS_PROCESSING_COMPLETE, 0 } };
    for (int i = 0; i < 4; i++) {
        const u64 a[8] = { (u32)context, events[i][0], events[i][1], events[i][1], arg, 0, 0, 0 };
        if (cellSysutilQueueGuestCallbackArgs(statusCb, a) != CELL_OK) {
            c->registered = 0;
            return FAIL(OUT_OF_MEMORY);
        }
    }
    return CELL_OK;
}

s32 sceNpTrophyGetRequiredDiskSpace(SceNpTrophyContext context,
                                    SceNpTrophyHandle handle,
                                    u64* reqSpace, u64 options)
{
    if (!reqSpace) return FAIL(INVALID_ARGUMENT);
    if (options) return FAIL(NOT_SUPPORTED);
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);

    /* Big-endian, like everything the title reads: LBP feeds this into its
     * free-space accounting. Once the set is installed nothing more is
     * required: Resistance 3 reads a non-zero answer as "trophies not
     * installed" and puts up its install prompt on every boot. */
    const TrophyContext* c = &s_contexts[context];
    const u64 required = trophy_installed(c) ? 0 : c->set ? c->set->space : TROPHY_PACK_SIZE;
    vm_write64(GUEST_EA(reqSpace), required);
    printf("[sceNpTrophy] GetRequiredDiskSpace(ctx=%d) -> 0x%llx bytes\n",
           context, (unsigned long long)required);
    return CELL_OK;
}

s32 sceNpTrophyGetGameInfo(SceNpTrophyContext context,
                           SceNpTrophyHandle handle,
                           SceNpTrophyGameDetails* details,
                           SceNpTrophyGameData* data)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    CHECK_REGISTERED(context);
    if (!details && !data) return FAIL(INVALID_ARGUMENT);

    /* [0]: all of them, then by grade in the order of the structs. */
    const TrophyContext* c = &s_contexts[context];
    u32 all[5] = {0}, got[5] = {0};
    for (u32 i = 0; i < c->total_trophies; i++) {
        if (!trophy_valid(c, (s32)i)) continue;
        const u32 g = trophy_grade(c, i);
        all[0]++;
        if (g) all[g]++;
        if (c->unlocked[i]) {
            got[0]++;
            if (g) got[g]++;
        }
    }
    if (details) {
        SceNpTrophyGameDetails* d = GUEST_PTR(details, SceNpTrophyGameDetails*);
        memset(d, 0, sizeof(*d));
        for (u32 i = 0; i < 5; i++) vm_write32(GUEST_EA(details) + i * 4, all[i]);
        snprintf(d->title, sizeof(d->title), "%s", c->set ? c->set->title : "PS3 Game");
        snprintf(d->description, sizeof(d->description), "%s", c->set ? c->set->detail : "Trophy set");
    }
    if (data)
        for (u32 i = 0; i < 5; i++) vm_write32(GUEST_EA(data) + i * 4, got[i]);

    printf("[sceNpTrophy] GetGameInfo(ctx=%d): %u of %u unlocked\n", context, got[0], all[0]);
    return CELL_OK;
}

s32 sceNpTrophyGetTrophyInfo(SceNpTrophyContext context,
                             SceNpTrophyHandle handle,
                             SceNpTrophyId trophyId,
                             SceNpTrophyDetails* details,
                             SceNpTrophyData* data)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    CHECK_REGISTERED(context);
    if (!details && !data) return FAIL(INVALID_ARGUMENT);

    const TrophyContext* c = &s_contexts[context];
    if (!trophy_valid(c, trophyId)) return FAIL(INVALID_TROPHY_ID);
    const TrophyDef* def = c->set ? &c->set->def[trophyId] : NULL;
    if (def && def->hidden && !c->unlocked[trophyId]) return FAIL(HIDDEN);

    if (details) {
        SceNpTrophyDetails* d = GUEST_PTR(details, SceNpTrophyDetails*);
        memset(d, 0, sizeof(*d));
        vm_write32(GUEST_EA(details), (u32)trophyId);
        vm_write32(GUEST_EA(details) + 4, trophy_grade(c, (u32)trophyId));
        if (def) {
            memcpy(d->name, def->name, sizeof(d->name));
            memcpy(d->description, def->detail, sizeof(d->description));
            d->hidden = (u8)def->hidden;
        } else {
            snprintf(d->name, sizeof(d->name), "Trophy %d", trophyId);
        }
    }
    if (data) {
        SceNpTrophyData* d = GUEST_PTR(data, SceNpTrophyData*);
        memset(d, 0, sizeof(*d));
        vm_write64(GUEST_EA(data), c->unlock_time[trophyId]);
        vm_write32(GUEST_EA(data) + 8, (u32)trophyId);
        d->unlocked = c->unlocked[trophyId];
    }
    return CELL_OK;
}

s32 sceNpTrophyUnlockTrophy(SceNpTrophyContext context,
                            SceNpTrophyHandle handle,
                            SceNpTrophyId trophyId,
                            SceNpTrophyId* platinumId)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    CHECK_REGISTERED(context);

    TrophyContext* c = &s_contexts[context];
    if (!trophy_valid(c, trophyId)) return FAIL(INVALID_TROPHY_ID);
    if (trophy_grade(c, (u32)trophyId) == SCE_NP_TROPHY_GRADE_PLATINUM)
        return FAIL(CANNOT_UNLOCK_PLATINUM);
    if (c->unlocked[trophyId]) return FAIL(ALREADY_UNLOCKED);

    const u64 now = (u64)time(NULL) * 1000000u + UNIX_EPOCH_TICK;
    c->unlocked[trophyId] = 1;
    c->unlock_time[trophyId] = now;
    printf("[sceNpTrophy] TROPHY UNLOCKED: #%d %s\n", trophyId,
           c->set ? c->set->def[trophyId].name : "");

    /* The platinum comes with the last of the trophies that count toward it. */
    s32 plat = c->set ? c->set->def[trophyId].platinum : -1;
    if (plat >= 0 && trophy_valid(c, plat) && !c->unlocked[plat]) {
        for (u32 i = 0; i < c->total_trophies; i++)
            if (c->set->def[i].present && c->set->def[i].platinum == plat && !c->unlocked[i]) {
                plat = -1;
                break;
            }
    } else {
        plat = -1;
    }
    if (plat >= 0) {
        c->unlocked[plat] = 1;
        c->unlock_time[plat] = now;
        printf("[sceNpTrophy] TROPHY UNLOCKED: #%d %s (platinum)\n", plat, c->set->def[plat].name);
    }
    if (platinumId) vm_write32(GUEST_EA(platinumId), (u32)plat);

    trophy_save(c);
    return CELL_OK;
}

s32 sceNpTrophyGetTrophyUnlockState(SceNpTrophyContext context,
                                    SceNpTrophyHandle handle,
                                    SceNpTrophyFlagArray* flags,
                                    u32* count)
{
    if (!flags || !count) return FAIL(INVALID_ARGUMENT);
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    CHECK_REGISTERED(context);

    const TrophyContext* c = &s_contexts[context];
    u32 bits[SCE_NP_TROPHY_MAX_NUM_TROPHIES / 32] = {0};
    for (u32 i = 0; i < c->total_trophies; i++)
        if (c->unlocked[i]) bits[i / 32] |= 1u << (i % 32);
    for (u32 i = 0; i < SCE_NP_TROPHY_MAX_NUM_TROPHIES / 32; i++)
        vm_write32(GUEST_EA(flags) + i * 4, bits[i]);
    vm_write32(GUEST_EA(count), c->total_trophies);
    return CELL_OK;
}

s32 sceNpTrophyGetGameProgress(SceNpTrophyContext context,
                               SceNpTrophyHandle handle,
                               s32* percentage)
{
    if (!percentage) return FAIL(INVALID_ARGUMENT);
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    CHECK_REGISTERED(context);

    TrophyContext* c = &s_contexts[context];
    const u32 total = c->total_trophies;
    const u32 pct = total ? (trophy_count_unlocked(c) * 100 + total / 2) / total : 0;
    vm_write32(GUEST_EA(percentage), pct);
    printf("[sceNpTrophy] GetGameProgress(ctx=%d) -> %u%%\n", context, pct);
    return CELL_OK;
}

static s32 trophy_icon(const TrophyContext* c, const char* name, void* buffer, u32* size)
{
    u32 len = 0;
    u8* png = c->set ? trp_file(c->set, name, &len) : NULL;
    if (!png) return FAIL(UNKNOWN_FILE);
    if (buffer && vm_read32(GUEST_EA(size)) >= len)
        memcpy(GUEST_PTR(buffer, void*), png, len);
    vm_write32(GUEST_EA(size), len);
    free(png);
    return CELL_OK;
}

s32 sceNpTrophyGetGameIcon(SceNpTrophyContext context, SceNpTrophyHandle handle,
                           void* buffer, u32* size)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    if (!size) return FAIL(INVALID_ARGUMENT);
    return trophy_icon(&s_contexts[context], "ICON0.PNG", buffer, size);
}

s32 sceNpTrophyGetTrophyIcon(SceNpTrophyContext context, SceNpTrophyHandle handle,
                             SceNpTrophyId trophyId, void* buffer, u32* size)
{
    CHECK_CONTEXT(context);
    CHECK_HANDLE(handle);
    if (!size) return FAIL(INVALID_ARGUMENT);
    CHECK_REGISTERED(context);
    const TrophyContext* c = &s_contexts[context];
    if (!trophy_valid(c, trophyId)) return FAIL(INVALID_TROPHY_ID);
    if (!c->unlocked[trophyId]) {
        if (c->set && c->set->def[trophyId].hidden) return FAIL(HIDDEN);
        return FAIL(LOCKED);
    }
    char name[32];
    snprintf(name, sizeof(name), "TROP%03d.PNG", trophyId);
    return trophy_icon(c, name, buffer, size);
}
