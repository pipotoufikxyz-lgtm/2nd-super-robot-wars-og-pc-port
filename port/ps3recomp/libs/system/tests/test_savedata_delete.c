/* cellSaveDataDelete2 with real folders and the real dialog code: a save goes
 * away only after a drawn question was answered with "Yes". CMake: savedata_delete.
 * Usage: test_savedata_delete <empty scratch folder> */
#include "../cellSaveData.c"
#include "../cellSysutil.h"
#include "../../../runtime/platform/win32_compat.h"
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
ps3_guest_caller_fn g_ps3_guest_caller;
const char* cellGame_get_title_id(void) { return "TEST00000"; }
static int s_events;
void cellSysutilQueueEvent(int slot, u32 status, u32 param) { (void)slot; (void)status; (void)param; s_events++; }
s32 cellSysutilQueueGuestCallback(u32 opd, u64 a, u64 b) { (void)opd; (void)a; (void)b; return 0; }
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*)) { (void)nid; (void)name; (void)fn; }
void cellMsgDialog_tick(void);
static s32 s_enter = 1;
s32 cellSysutil_enter_button(void) { return s_enter; }

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e); failures++; } } while (0)

static char s_dir[1024];
static void make_save(const char* name)
{
    char p[1200]; FILE* f;
    build_save_path(p, sizeof p, name); ensure_dirs(p);
    snprintf(p, sizeof p, "%s/%s/PARAM.SFO", s_save_root, name); f = fopen(p, "wb"); fprintf(f, "TITLE=%s\n", name); fclose(f);
    snprintf(p, sizeof p, "%s/%s/DATA", s_save_root, name); f = fopen(p, "wb"); fputs("x", f); fclose(f);
}
static int has(const char* name) { char p[1200]; build_save_path(p, sizeof p, name); return dir_has_save(p); }

/* The other side: a thread that draws and polls like the title, with a script of
 * buttons. One step is pressed for some polls and released again. */
static const u32* s_script; static int s_draw, s_poll, s_stop, s_step, s_hold, s_seen_cursor, s_questions;
static char s_text[1024];
static u32 pad(int on)
{
    if (!on || !s_script) return 0;
    if (s_hold++ < 3) return s_step ? 0 : 0x4000;      /* first: CROSS still held from the menu */
    if (s_hold < 7 || s_hold % 6 < 3) return 0;
    const u32 b = s_script[s_step];
    if (s_hold % 6 == 5 && b) s_step++;
    return b;
}
static DWORD WINAPI title(LPVOID unused)
{
    CellMsgDialogView v; static char last[1024];
    (void)unused;
    while (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
        if (s_draw) {
            cellMsgDialog_view(&v);
            if (v.open && strcmp(last, v.msg)) { strcpy(last, v.msg); s_questions++; s_seen_cursor = v.cursor; strcpy(s_text, v.msg); }
            if (!v.open) last[0] = 0;
        }
        if (s_poll) cellMsgDialog_tick();
        Sleep(4);
    }
    return 0;
}
static s32 run(const u32* script, int draw, int poll)
{
    s_script = script; s_draw = draw; s_poll = poll; s_stop = s_step = s_hold = s_questions = 0; s_seen_cursor = -1;
    HANDLE t = CreateThread(NULL, 0, title, NULL, 0, NULL);
    const s32 r = cellSaveDataDelete2(0xFFFFFFFF);
    __atomic_store_n(&s_stop, 1, __ATOMIC_RELEASE);
    WaitForSingleObject(t, INFINITE); CloseHandle(t);
    return r;
}

/* A title's stat callback that gives a fixed answer, as the guest would. */
static s32 s_answer;
static void stat_cb(u32 opd, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7) { (void)opd; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; vm_write32((u32)a0, (u32)s_answer); }

int main(int argc, char** argv)
{
    enum { LEFT = 0x80, CIRCLE = 0x2000, CROSS = 0x4000 };
    if (argc != 2) return 90;
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(s_dir, sizeof s_dir, "%s", argv[1]);
#ifdef _WIN32
    _putenv_s("PS3_GAMEDATA_ROOT", s_dir); _putenv("MSGDIALOG_ANSWER=");
#else
    setenv("PS3_GAMEDATA_ROOT", s_dir, 1); unsetenv("MSGDIALOG_ANSWER");
#endif
    adopt_gamedata_root();
    make_save("TEST00000-01"); make_save("TEST00000-02"); make_save("OTHER0000-01");

    /* nothing can draw: cancelled, nothing deleted */
    CHECK(cellSaveDataDelete2(0) == SAVEDATA_CANCEL && has("TEST00000-01") && has("TEST00000-02"));
    cellMsgDialog_set_ui(pad);

    /* the button held when the question opens does not answer it; cancel ends it */
    static const u32 cancel[] = { CIRCLE, 0 };
    CHECK(run(cancel, 1, 1) == SAVEDATA_CANCEL && s_questions == 1 && s_seen_cursor == 1);
    CHECK(has("TEST00000-01") && has("TEST00000-02"));

    /* the text names the buttons the dialog really takes, for both settings */
    CHECK(strstr(s_text, "\xC3\x97: select    \xE2\x97\x8B: cancel"));
    s_enter = 0;
    static const u32 cancel_x[] = { LEFT, 0x8000, CROSS, 0 };
    CHECK(run(cancel_x, 1, 1) == SAVEDATA_CANCEL && s_questions == 1);
    CHECK(strstr(s_text, "\xE2\x97\x8B: select    \xC3\x97: cancel"));
    CHECK(has("TEST00000-01") && has("TEST00000-02"));
    s_enter = 1;

    /* cursor starts on "No": two confirms keep both */
    static const u32 no[] = { CROSS, CROSS, 0 };
    CHECK(run(no, 1, 1) == SAVEDATA_CANCEL && s_questions == 2);
    CHECK(has("TEST00000-01") && has("TEST00000-02"));

    /* not drawn / pad not polled: taken back after ASK_STALL_MS */
    static const u32 yes[] = { LEFT, CROSS, CIRCLE, 0 };
    CHECK(run(yes, 1, 0) == SAVEDATA_CANCEL && has("TEST00000-01"));
    static const u32 none[] = { 0 };
    CHECK(run(none, 0, 1) == SAVEDATA_CANCEL && has("TEST00000-01"));

    /* a dialog of the title is open: it is left alone */
    vm_base = calloc(1, 4096); memcpy(vm_base + 0x100, "guest", 6);
    CHECK(cellMsgDialogOpen2(0x10, (void*)0x100, NULL, NULL, NULL) == CELL_OK);
    CHECK(cellSaveDataDelete2(0) == SAVEDATA_CANCEL && has("TEST00000-01"));
    CellMsgDialogView v; cellMsgDialog_view(&v);
    CHECK(v.open && !strcmp(v.msg, "guest"));
    CHECK(cellMsgDialogClose(0) == CELL_OK);

    /* yes to the first, cancel at the second */
    CHECK(run(yes, 1, 1) == SAVEDATA_CANCEL && s_questions == 2);
    CHECK(!has("TEST00000-01") && has("TEST00000-02") && has("OTHER0000-01"));
    char p[1200]; build_save_path(p, sizeof p, "TEST00000-01"); CHECK(!dir_exists(p));

    /* other titles' saves are never offered */
    static const u32 yes1[] = { LEFT, CROSS, 0 };
    CHECK(run(yes1, 1, 1) == SAVEDATA_CANCEL && !has("TEST00000-02") && has("OTHER0000-01"));
    CHECK(s_events > 0);

    /* no save, and the callback says so: CBRESULT, as RPCS3 answers for every
     * call; only the old AutoLoad keeps its CELL_OK (see there) */
    vm_base = realloc(vm_base, 0x40000); memset(vm_base, 0, 0x40000);
    cellSaveData_set_scratch_region(0x10000, 0x20000); g_ps3_guest_caller = stat_cb;
    strcpy((char*)vm_base + 0x200, "TEST00000-SYS");
#define CALL(f) f(1, (const char*)0x200, 0, (void*)0x300, (void*)0x400, NULL, 0, NULL)
    for (s_answer = -5; s_answer < 0; s_answer++) {
        CHECK(CALL(cellSaveDataAutoLoad2) == CELL_SAVEDATA_ERROR_CBRESULT);
        CHECK(CALL(cellSaveDataAutoSave2) == CELL_SAVEDATA_ERROR_CBRESULT);
        CHECK(CALL(cellSaveDataAutoLoad) == (s_answer == -4 ? CELL_OK : CELL_SAVEDATA_ERROR_CBRESULT));
    }
    s_answer = 1; CHECK(CALL(cellSaveDataAutoLoad2) == CELL_OK);

    if (failures) return 1;
    puts("PASS: a save is deleted only after a drawn question was answered with yes");
    return 0;
}
