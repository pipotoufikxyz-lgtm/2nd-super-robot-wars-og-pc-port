/*
 * ps3recomp - cellMsgDialog HLE implementation
 *
 * Prints dialog messages to stdout and queues callbacks for sysutil polling.
 * The picture is drawn by the video backend (msgdialog_draw.c) when it installed
 * itself with cellMsgDialog_set_ui; otherwise dialogs are answered automatically.
 */

#include "cellMsgDialog.h"
#include "cellSysutil.h"
#include "ps3emu/guest_call.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>   /* tolower: the yes/no auto-answer heuristic */
#include "../../runtime/platform/win32_compat.h"   /* GetTickCount64 on POSIX too */
#include "../../runtime/ppu/ppu_memory.h"   /* GUEST_PTR, vm_read/vm_write: guest EA -> host */

/* Pointer parameters here are GUEST addresses, and the dialog callback is a
 * guest OPD -- the HLE ABI adapter passes both straight through as guest
 * values. Printing msgString as a host char* faulted the moment Tokyo Jungle
 * opened its data-install prompt, and calling s_callback as a host function
 * pointer would jump into the middle of guest memory. */
extern uint8_t* vm_base;

static const char* guest_str(const void* p)
{
    uint32_t ea = (uint32_t)(uintptr_t)p;
    return (ea && vm_base) ? (const char*)(vm_base + ea) : "<null>";
}

/* Do not run a completion before Open2 returns: games establish their
 * dialog wait state after opening, then consume the result on a sysutil poll. */
static s32 queue_dialog_callback(CellMsgDialogCallback cb, int32_t result,
                                 void* userdata)
{
    return cellSysutilQueueGuestCallback((u32)(uintptr_t)cb,
        (u64)(int64_t)result, (u64)(uintptr_t)userdata);
}

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

static int                   s_dialog_open = 0;
static CellMsgDialogCallback s_callback    = NULL;
static void*                 s_userdata    = NULL;
static CellMsgDialogType     s_type        = 0;

/* Deadline for auto-dismissing a no-button dialog; 0 = not armed.
 *
 * A BUTTON_TYPE_NONE dialog waits for the title to take it down (see
 * cellMsgDialogOpen2), which is right for a progress notice the title closes
 * itself -- Virtua Fighter 5 Aborts its "Checking game data" notice when the
 * check finishes. It is wrong for the notice at the END of that check:
 * "Check complete." is a no-button dialog the title expects a PERSON to
 * dismiss, and with nobody there the title waits on it forever.
 *
 * Both arrive as type 0x01, so nothing in the type distinguishes them, and
 * guessing from the message text would be the same fragile trick the yes/no
 * answer already has to use. A grace period needs no guess: the title gets
 * first refusal on closing its own dialog, and only one it has left up beyond
 * the deadline is dismissed for it. MSGDIALOG_AUTODISMISS_MS tunes it; 0 waits
 * forever, which is the behaviour to pick if a title turns out to hold a
 * legitimate notice open longer than the default. */
static ULONGLONG s_nobutton_deadline = 0;



static unsigned nobutton_grace_ms(void)
{
    static int ms = -1;
    if (ms < 0) { const char* e = getenv("MSGDIALOG_AUTODISMISS_MS");
                  ms = e ? atoi(e) : 2000; if (ms < 0) ms = 0; }
    return (unsigned)ms;
}


/* Progress bar state */
#define MAX_PROGRESS_BARS 2

typedef struct {
    u32  value;
    char message[256];
} ProgressBarState;

static ProgressBarState s_progress[MAX_PROGRESS_BARS];

/* The drawn dialog. The title's threads change it, the present thread reads it. */
static u32 (*s_ui_pad)(int on);
static volatile long s_ui_lock;
static u32  s_ui_gen;
static char s_ui_msg[1024];
static int  s_ui_cursor;
static u32  s_ui_prev;         /* buttons at the last poll: only a new press counts */

/* The system's own question (cellMsgDialog_ask). It has no guest callback. */
enum { ASK_NONE, ASK_WAITING, ASK_ANSWERED };
static int       s_ask, s_ask_result;
static const CellMsgDialogRow* s_list;        /* cellMsgDialog_choose: the caller's entries */
static int       s_list_n, s_list_top;
static ULONGLONG s_ask_drawn, s_ask_polled;   /* last time it was drawn / the pad was read */
static void ask_finish(int result)            /* with ui_lock held */
{
    if (s_ask == ASK_WAITING) { s_ask_result = result; s_ask = ASK_ANSWERED; s_dialog_open = 0; }
}

static void ui_lock(void)   { while (__atomic_exchange_n(&s_ui_lock, 1, __ATOMIC_ACQUIRE)) { } }
static void ui_unlock(void) { s_ui_gen++; __atomic_store_n(&s_ui_lock, 0, __ATOMIC_RELEASE); }

void cellMsgDialog_set_ui(u32 (*pad)(int on)) { s_ui_pad = pad; }

u32 cellMsgDialog_view(CellMsgDialogView* v)
{
    ui_lock();
    memset(v, 0, sizeof *v);
    v->open = s_dialog_open && s_ui_pad;
    if (v->open && s_ask == ASK_WAITING) s_ask_drawn = GetTickCount64();
    v->type = s_type;
    v->cursor = s_ui_cursor;
    v->bars = (s_type >> 12) & 3;
    memcpy(v->msg, s_ui_msg, sizeof v->msg);
    for (int i = 0; i < 2; i++) {
        v->value[i] = s_progress[i].value;
        memcpy(v->bar_msg[i], s_progress[i].message, sizeof v->bar_msg[i]);
    }
    v->list = v->open && s_list;
    if (v->list) {
        v->rows = s_list_n;
        v->top  = s_list_top;
        for (int i = 0; i < MSGDIALOG_ROWS && v->top + i < s_list_n; i++) v->row[i] = s_list[v->top + i];
    }
    const u32 gen = s_ui_gen;
    __atomic_store_n(&s_ui_lock, 0, __ATOMIC_RELEASE);
    return gen;
}

/* The system tells the title that it draws over it, and when it stops. */
static void ui_drawing(int begin)
{
    if (!s_ui_pad) return;
    for (int slot = 0; slot < 4; slot++)
        cellSysutilQueueEvent(slot, begin ? CELL_SYSUTIL_DRAWING_BEGIN : CELL_SYSUTIL_DRAWING_END, 0);
    if (!begin) s_ui_pad(0);
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

/* Does this yes/no prompt offer to ABORT something the title is doing?
 * Case-insensitive substring match on the words a title uses for it. Only
 * consulted when MSGDIALOG_ANSWER is unset; the call site explains why the
 * dialog's own type field cannot answer this. */
static int msg_offers_to_abort(const char* msg)
{
    static const char* const words[] = { "cancel", "quit", "abort", NULL };
    if (!msg) return 0;
    for (int w = 0; words[w]; w++) {
        const size_t n = strlen(words[w]);
        for (const char* p = msg; *p; p++) {
            size_t i = 0;
            while (i < n && p[i] && (char)tolower((unsigned char)p[i]) == words[w][i]) i++;
            if (i == n) return 1;
        }
    }
    return 0;
}

s32 cellMsgDialogOpen2(CellMsgDialogType type, const char* msgString,
                        CellMsgDialogCallback callback, void* userdata,
                        void* extParam)
{
    printf("[cellMsgDialog] Open2(type=0x%08X, msg='%s')\n",
           type, guest_str(msgString));

    if (s_dialog_open) {
        printf("[cellMsgDialog] WARNING: dialog already open, closing previous\n");
    }

    ui_lock();
    ask_finish(CELL_MSGDIALOG_BUTTON_ESCAPE);   /* the title's dialog goes first */
    s_dialog_open = 1;
    s_callback    = callback;
    s_userdata    = userdata;
    s_type        = type;
    memset(s_progress, 0, sizeof(s_progress));
    snprintf(s_ui_msg, sizeof s_ui_msg, "%s", msgString ? guest_str(msgString) : "");
    s_ui_cursor = (type & CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_NO) != 0;
    s_ui_prev   = 0xFFFF;
    ui_unlock();

    /* Print the message so developers can see it */
    if (msgString) {
        printf("========================================\n");
        printf("[DIALOG] %s\n", guest_str(msgString));
        printf("========================================\n");
    }

    /* Determine button type and auto-respond */
    u32 button_type = type & 0x00000030;
    int has_progress = (type & 0x0000F000) != 0;

    /* A BUTTON_TYPE_NONE dialog is an informational notice with no buttons: on
     * hardware it stays on screen until the TITLE takes it down with
     * cellMsgDialogClose/Abort. Close invokes its callback; Abort discards it. We used
     * to queue that callback immediately, which told the title its own notice
     * had already been dismissed.
     *
     * Virtua Fighter 5 shows what that costs. It puts up "Checking game data.
     * This may take several minutes" (type 0x01 -- SE_NORMAL, BUTTON_TYPE_NONE),
     * we instantly reported it closed, the title read that as the player
     * backing out and asked "Are you sure you want to cancel checking the game
     * data?", and on being told no it reopened the notice -- 26 times in a
     * 260-second boot, which is where the boot time was going.
     *
     * So a no-button dialog waits, exactly like the progress bar already did.
     * Close() queues BUTTON_NONE; Abort() removes it without a callback. */
    /* OFF BY DEFAULT, and that is a deliberate retreat rather than a doubt
     * about the diagnosis. Holding the no-button dialog open is what hardware
     * does and it removes VF5's check loop completely (26 reopenings -> 1).
     * It then stalls the title HARDER than the bug did: it stops flipping
     * altogether at ~3,300 frames, where the old behaviour looped noisily but
     * still reached its logo sequence. Dismissing the leftover "Check
     * complete." after a grace period does not help, as NONE or as ESCAPE, and
     * neither does absorbing the title's own Close/Abort afterwards -- all
     * three were built and measured. So there is a third thing VF5 needs after
     * its game-data check that we do not do, and the loop was hiding it.
     *
     * Correct-but-hangs is worse than wrong-but-boots for a title people are
     * trying to run, so this waits behind MSGDIALOG_NOBUTTON_WAITS=1 until the
     * stall behind it is understood. */
    static int nobutton_waits = -1;
    if (nobutton_waits < 0) nobutton_waits = getenv("MSGDIALOG_NOBUTTON_WAITS") ? 1 : 0;
    int stays_open = has_progress ||
                     (nobutton_waits &&
                      button_type == CELL_MSGDIALOG_TYPE_BUTTON_TYPE_NONE);

    if (s_ui_pad && !getenv("MSGDIALOG_ANSWER")) {
        /* Drawn: the player answers it (cellMsgDialog_tick) or the title closes it. */
        s_nobutton_deadline = 0;
        ui_drawing(1);
        return CELL_OK;
    }

    if (!stays_open) {
        /* Queue the headless auto-response for non-progress dialogs */
        s32 result = CELL_MSGDIALOG_BUTTON_OK;

        if (button_type == CELL_MSGDIALOG_TYPE_BUTTON_TYPE_YESNO) {
            /* MSGDIALOG_ANSWER=no answers every yes/no prompt NO instead. The
             * auto-answer is a guess about what the title wants, and yes is not
             * always the boot-friendliest one: a "use game data?" prompt
             * answered yes sends the title down an install/cache path a port may
             * have nothing behind, where no just plays from disc. A knob costs
             * less than a rebuild to try the other branch. */
            /* MSGDIALOG_ANSWER=auto answers whichever button lets the title
             * CONTINUE -- NO for a prompt that offers to abort something, YES
             * otherwise:
             *
             *   "Do you want to use game data?"               -> YES
             *   "Are you sure you want to cancel checking the
             *    game data?"                                  -> NO
             *   "Do you want to cancel the load operation?"   -> NO
             *
             * That is what a person would answer, and it stops the runtime
             * cancelling a title's own work. It is NOT the default, and that is
             * a measurement rather than a preference.
             *
             * Virtua Fighter 5 asks the last two during its boot. Answered YES
             * it cancels its own game-data check and then its own load, which
             * sounds unambiguously bad -- but cancelling the check is how that
             * title gets ON with its boot here, and answering NO instead leaves
             * it reopening the check forever. Over five minutes, =auto executes
             * 0 draw groups; the default YES executes 12,829 and reaches
             * cellSaveDataFixedLoad2. So the destructive answer is currently
             * the one that works, which means something downstream of a
             * COMPLETED check is missing, and being right about the button is
             * worth less than the title booting until that is found.
             *
             * The dialog TYPE cannot decide this either way: both VF5 prompts
             * arrive as 0x11 with the default cursor on YES, because on
             * hardware the cursor only says where the highlight starts and a
             * person reads the sentence. So =auto keys on the text, English
             * words only, and a localised build falls through to YES. */
            static int forced = -1;   /* 0 = force YES, 1 = force NO, 2 = auto */
            if (forced < 0) {
                const char* e = getenv("MSGDIALOG_ANSWER");
                if      (e && (e[0] == 'n' || e[0] == 'N')) forced = 1;   /* always NO */
                else if (e && (e[0] == 'a' || e[0] == 'A')) forced = 2;   /* heuristic */
                else                                        forced = 0;   /* always YES (default) */
            }
            int auto_no = (forced == 2) ? msg_offers_to_abort(guest_str(msgString)) : 0;
            int no_ = (forced == 2) ? auto_no : forced;
            result = no_ ? CELL_MSGDIALOG_BUTTON_NO : CELL_MSGDIALOG_BUTTON_YES;
            printf("[cellMsgDialog] Auto-responding: %s%s\n", no_ ? "NO" : "YES",
                   auto_no ? " (prompt offers to abort)" : "");
        } else if (button_type == CELL_MSGDIALOG_TYPE_BUTTON_TYPE_OK) {
            result = CELL_MSGDIALOG_BUTTON_OK;
            printf("[cellMsgDialog] Auto-responding: OK\n");
        } else {
            result = CELL_MSGDIALOG_BUTTON_NONE;
            printf("[cellMsgDialog] Auto-responding: NONE (no buttons)\n");
        }

        /* Close and queue the callback; never enter guest code here. */
        s_dialog_open = 0;
        if (s_callback) {
            CellMsgDialogCallback cb = s_callback;
            s_callback = NULL;
            return queue_dialog_callback(cb, result, s_userdata);
        }
    } else {
        printf("[cellMsgDialog] %s dialog opened (waits for Close/Abort)\n",
               has_progress ? "Progress bar" : "No-button");
        s_nobutton_deadline = (!has_progress && nobutton_grace_ms())
            ? GetTickCount64() + nobutton_grace_ms() : 0;
    }

    return CELL_OK;
}

/* cellMsgDialogOpen -- the pre-3.40 entry point, identical arguments and
 * behaviour to Open2 (RPCS3 forwards it the same way). Registering only Open2
 * meant a title on the older API got the unresolved-NID default and then waited
 * forever for a callback that could never fire. Virtua Fighter 5 opens one
 * during boot and stops dead there. */
s32 cellMsgDialogOpen(CellMsgDialogType type, const char* msgString,
                      CellMsgDialogCallback callback, void* userdata,
                      void* extParam)
{
    return cellMsgDialogOpen2(type, msgString, callback, userdata, extParam);
}

s32 cellMsgDialogClose(float delayMs)
{
    printf("[cellMsgDialog] Close(delay=%.1f ms)\n", delayMs);

    if (!s_dialog_open || s_ask == ASK_WAITING) {   /* the system's question is not the title's to close */
        return CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;
    }

    ui_lock();
    s_dialog_open = 0;
    ui_unlock();
    ui_drawing(0);
    s_nobutton_deadline = 0;

    if (s_callback) {
        CellMsgDialogCallback cb = s_callback;
        s_callback = NULL;
        return queue_dialog_callback(cb, CELL_MSGDIALOG_BUTTON_NONE, s_userdata);
    }

    return CELL_OK;
}

s32 cellMsgDialogAbort(void)
{
    printf("[cellMsgDialog] Abort()\n");

    /* Abort removes a dialog without reporting a button press. It also
     * succeeds when no dialog is open (RPCS3 documents this as HW-tested).
     * A queued ESCAPE here can cancel the title's next dialog or operation. */
    if (s_ask == ASK_WAITING) return CELL_OK;
    const int was_open = s_dialog_open;
    ui_lock();
    s_dialog_open = 0;
    ui_unlock();
    if (was_open) ui_drawing(0);
    s_nobutton_deadline = 0;
    s_callback = NULL;
    s_userdata = NULL;

    return CELL_OK;
}

s32 cellMsgDialogProgressBarSetMsg(u32 progressBarIndex, const char* msgString)
{
    if (progressBarIndex >= MAX_PROGRESS_BARS)
        return CELL_MSGDIALOG_ERROR_PARAM;

    if (!s_dialog_open)
        return CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;

    if (msgString) {
        strncpy(s_progress[progressBarIndex].message, GUEST_PTR(msgString, const char*),
                sizeof(s_progress[progressBarIndex].message) - 1);
        s_progress[progressBarIndex].message[sizeof(s_progress[progressBarIndex].message) - 1] = '\0';
        ui_lock(); ui_unlock();
        printf("[cellMsgDialog] ProgressBar[%u] msg='%s'\n", progressBarIndex, guest_str(msgString));
    }

    return CELL_OK;
}

s32 cellMsgDialogProgressBarReset(u32 progressBarIndex)
{
    if (progressBarIndex >= MAX_PROGRESS_BARS)
        return CELL_MSGDIALOG_ERROR_PARAM;

    if (!s_dialog_open)
        return CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;

    s_progress[progressBarIndex].value = 0;
    ui_lock(); ui_unlock();
    printf("[cellMsgDialog] ProgressBar[%u] reset to 0%%\n", progressBarIndex);

    return CELL_OK;
}

s32 cellMsgDialogProgressBarInc(u32 progressBarIndex, u32 delta)
{
    if (progressBarIndex >= MAX_PROGRESS_BARS)
        return CELL_MSGDIALOG_ERROR_PARAM;

    if (!s_dialog_open)
        return CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;

    s_progress[progressBarIndex].value += delta;
    if (s_progress[progressBarIndex].value > 100)
        s_progress[progressBarIndex].value = 100;
    ui_lock(); ui_unlock();

    printf("[cellMsgDialog] ProgressBar[%u] = %u%%\n",
           progressBarIndex, s_progress[progressBarIndex].value);

    return CELL_OK;
}


/* Keep the cursor among the entries on the screen. */
enum { LIST_PICK = 1000 };
static void list_scroll(void)
{
    if (s_ui_cursor < s_list_top) s_list_top = s_ui_cursor;
    if (s_ui_cursor >= s_list_top + MSGDIALOG_ROWS) s_list_top = s_ui_cursor - MSGDIALOG_ROWS + 1;
}

/* Called from cellSysutilCheckCallback each time the title polls sysutil.
 * Dismisses a no-button dialog the title has left open past its grace period;
 * see s_nobutton_deadline for why this cannot be decided at open time. */
void cellMsgDialog_tick(void)
{
    if (s_ui_pad && s_dialog_open && !s_nobutton_deadline) {
        enum { LEFT = 0x80, RIGHT = 0x20 };
        extern s32 cellSysutil_enter_button(void);   /* 0 circle, 1 cross */
        const u32 ENTER = cellSysutil_enter_button() ? 0x4000 : 0x2000, BACK = ENTER ^ 0x6000;
        const u32 now = s_ui_pad(1), hit = now & ~s_ui_prev;
        s_ui_prev = now;
        if (s_ask == ASK_WAITING) s_ask_polled = GetTickCount64();
        const u32 buttons = s_type & 0x30;
        const int can_cancel = !(s_type & CELL_MSGDIALOG_TYPE_DISABLE_CANCEL_ON);
        int result = 0;
        if (s_list) {
            enum { UP = 0x10, DOWN = 0x40 };
            const int n = s_list_n;
            int c = s_ui_cursor;
            if (n > 0) {
                if (hit & UP)    c = c ? c - 1 : n - 1;
                if (hit & DOWN)  c = c + 1 < n ? c + 1 : 0;
                if (hit & LEFT)  c = c > MSGDIALOG_ROWS ? c - MSGDIALOG_ROWS : 0;
                if (hit & RIGHT) c = c + MSGDIALOG_ROWS < n ? c + MSGDIALOG_ROWS : n - 1;
                if (hit & ENTER) result = LIST_PICK + c;
            }
            if (c != s_ui_cursor) { ui_lock(); s_ui_cursor = c; list_scroll(); ui_unlock(); }
        } else if (buttons == CELL_MSGDIALOG_TYPE_BUTTON_TYPE_YESNO) {
            const int c = hit & LEFT ? 0 : hit & RIGHT ? 1 : s_ui_cursor;
            if (c != s_ui_cursor) { ui_lock(); s_ui_cursor = c; ui_unlock(); }
            if (hit & ENTER) result = c ? CELL_MSGDIALOG_BUTTON_NO : CELL_MSGDIALOG_BUTTON_YES;
        } else if (buttons == CELL_MSGDIALOG_TYPE_BUTTON_TYPE_OK && (hit & ENTER)) {
            result = CELL_MSGDIALOG_BUTTON_OK;
        }
        if (!result && can_cancel && !(s_type & 0x3000) && (hit & BACK)) result = CELL_MSGDIALOG_BUTTON_ESCAPE;
        if (result) {
            printf("[cellMsgDialog] the player answered %d\n", result);
            ui_lock();
            const int asked = s_ask == ASK_WAITING;
            ask_finish(result);
            s_dialog_open = 0;
            ui_unlock();
            ui_drawing(0);
            if (asked) return;
            CellMsgDialogCallback cb = s_callback;
            s_callback = NULL;
            if (cb) queue_dialog_callback(cb, result, s_userdata);
        }
        return;
    }
    if (!s_dialog_open || !s_nobutton_deadline) return;
    if (GetTickCount64() < s_nobutton_deadline) return;
    s_nobutton_deadline = 0;
    s_dialog_open = 0;
    printf("[cellMsgDialog] no-button dialog auto-dismissed after %u ms\n",
           nobutton_grace_ms());
    if (s_callback) {
        CellMsgDialogCallback cb = s_callback;
        s_callback = NULL;
        queue_dialog_callback(cb, CELL_MSGDIALOG_BUTTON_NONE, s_userdata);
    }
}

/* The dialog is drawn with the title's frames and the pad is read when it polls
 * sysutil, both on other threads. If either stops for ASK_STALL_MS the question
 * is not on the screen or cannot be answered, so it is taken back. */
#define ASK_STALL_MS 5000
#define ASK_NOT_SHOWN (-100)
static s32 ask_run(const char* utf8, u32 type, const CellMsgDialogRow* rows, int n, int start);

s32 cellMsgDialog_choose(const char* title, const CellMsgDialogRow* rows, int n, int start)
{
    printf("[cellMsgDialog] system list: %s (%d entries)\n", title, n);
    if (getenv("MSGDIALOG_ANSWER")) return -2;
    const s32 r = ask_run(title, CELL_MSGDIALOG_TYPE_BUTTON_TYPE_NONE, rows, n, start);
    return r >= LIST_PICK ? r - LIST_PICK : r == ASK_NOT_SHOWN ? -2 : -1;
}

s32 cellMsgDialog_ask(const char* utf8)
{
    printf("[cellMsgDialog] system question: %s\n", utf8);
    const char* e = getenv("MSGDIALOG_ANSWER");
    if (e) {
        const int yes = e[0] == 'y' || e[0] == 'Y';
        printf("[cellMsgDialog] MSGDIALOG_ANSWER: %s\n", yes ? "YES" : "NO");
        return yes ? CELL_MSGDIALOG_BUTTON_YES : CELL_MSGDIALOG_BUTTON_NO;
    }
    const s32 r = ask_run(utf8, CELL_MSGDIALOG_TYPE_BUTTON_TYPE_YESNO | CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_NO, NULL, 0, 1);
    return r == ASK_NOT_SHOWN ? CELL_MSGDIALOG_BUTTON_ESCAPE : r;
}

static s32 ask_run(const char* utf8, u32 type, const CellMsgDialogRow* rows, int n, int start)
{
    ui_lock();
    if (!s_ui_pad || s_dialog_open || s_ask != ASK_NONE) {
        ui_unlock();
        printf("[cellMsgDialog] cannot ask (%s) -> cancel\n", s_ui_pad ? "another dialog is open" : "nothing draws dialogs");
        return ASK_NOT_SHOWN;
    }
    s_callback    = NULL;
    s_userdata    = NULL;
    s_type        = type;
    s_nobutton_deadline = 0;
    memset(s_progress, 0, sizeof s_progress);
    snprintf(s_ui_msg, sizeof s_ui_msg, "%s", utf8);
    s_ui_cursor   = start;
    s_list        = rows;
    s_list_n      = n;
    s_list_top    = 0;
    list_scroll();
    s_ui_prev     = 0xFFFF;
    s_ask_drawn   = s_ask_polled = GetTickCount64();
    s_ask         = ASK_WAITING;
    s_dialog_open = 1;
    ui_unlock();
    ui_drawing(1);

    for (;;) {
        Sleep(10);
        ui_lock();
        const ULONGLONG now = GetTickCount64();
        const int stalled = s_ask == ASK_WAITING &&
            (now > s_ask_drawn + ASK_STALL_MS || now > s_ask_polled + ASK_STALL_MS);
        if (stalled) ask_finish(ASK_NOT_SHOWN);
        const int done = s_ask == ASK_ANSWERED, result = s_ask_result;
        if (done) { s_ask = ASK_NONE; s_list = NULL; }
        ui_unlock();
        if (stalled) {
            ui_drawing(0);
            printf("[cellMsgDialog] the question was not drawn or the pad not read for %d ms -> cancel\n", ASK_STALL_MS);
        }
        if (done) return result;
    }
}
