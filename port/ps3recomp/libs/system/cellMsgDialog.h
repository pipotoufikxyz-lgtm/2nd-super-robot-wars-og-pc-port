/*
 * ps3recomp - cellMsgDialog HLE
 *
 * System message dialog: yes/no, ok, progress bar.
 */

#ifndef PS3RECOMP_CELL_MSGDIALOG_H
#define PS3RECOMP_CELL_MSGDIALOG_H

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Constants
 * -----------------------------------------------------------------------*/

/* Dialog type flags (bitfield packed into CellMsgDialogType) */
#define CELL_MSGDIALOG_TYPE_SE_TYPE_ERROR          0x00000000
#define CELL_MSGDIALOG_TYPE_SE_TYPE_NORMAL         0x00000001
#define CELL_MSGDIALOG_TYPE_SE_MUTE_ON             0x00000002
#define CELL_MSGDIALOG_TYPE_BG_VISIBLE             0x00000004
#define CELL_MSGDIALOG_TYPE_BG_INVISIBLE           0x00000000
#define CELL_MSGDIALOG_TYPE_BUTTON_TYPE_NONE       0x00000000
#define CELL_MSGDIALOG_TYPE_BUTTON_TYPE_YESNO      0x00000010
#define CELL_MSGDIALOG_TYPE_BUTTON_TYPE_OK         0x00000020
#define CELL_MSGDIALOG_TYPE_DISABLE_CANCEL_ON      0x00000080
#define CELL_MSGDIALOG_TYPE_DISABLE_CANCEL_OFF     0x00000000
#define CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_YES     0x00000000
#define CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_NO      0x00000100
#define CELL_MSGDIALOG_TYPE_PROGRESSBAR_NONE       0x00000000
#define CELL_MSGDIALOG_TYPE_PROGRESSBAR_SINGLE     0x00001000
#define CELL_MSGDIALOG_TYPE_PROGRESSBAR_DOUBLE     0x00002000

/* Button results */
/* Result of a dialog the title closed itself (cellMsgDialogClose), and the one nothing answered: NONE is -1 and
 * INVALID is 0, as in RPCS3. A title that tests the result for -1 never saw a close with these swapped. */
#define CELL_MSGDIALOG_BUTTON_NONE     (-1)
#define CELL_MSGDIALOG_BUTTON_INVALID  0
#define CELL_MSGDIALOG_BUTTON_OK       1
#define CELL_MSGDIALOG_BUTTON_YES      1
#define CELL_MSGDIALOG_BUTTON_NO       2
#define CELL_MSGDIALOG_BUTTON_ESCAPE   3

/* Error codes */
#define CELL_MSGDIALOG_ERROR_PARAM         (s32)(CELL_ERROR_BASE_SYSUTIL | 0x01)
#define CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED (s32)(CELL_ERROR_BASE_SYSUTIL | 0x10)

/* ---------------------------------------------------------------------------
 * Types
 * -----------------------------------------------------------------------*/

typedef u32 CellMsgDialogType;

/* Callback: called when dialog closes */
typedef void (*CellMsgDialogCallback)(s32 buttonType, void* userdata);

/* ---------------------------------------------------------------------------
 * Functions
 * -----------------------------------------------------------------------*/

s32 cellMsgDialogOpen(CellMsgDialogType type, const char* msgString,
                      CellMsgDialogCallback callback, void* userdata,
                      void* extParam);
s32 cellMsgDialogOpen2(CellMsgDialogType type, const char* msgString,
                        CellMsgDialogCallback callback, void* userdata,
                        void* extParam);

s32 cellMsgDialogClose(float delayMs);

s32 cellMsgDialogAbort(void);

s32 cellMsgDialogProgressBarSetMsg(u32 progressBarIndex, const char* msgString);

s32 cellMsgDialogProgressBarReset(u32 progressBarIndex);

s32 cellMsgDialogProgressBarInc(u32 progressBarIndex, u32 delta);

/* A host that can draw the dialog and read the pad installs `pad` (cellPad's
 * cellPad_system_read) here. From then on dialogs stay up until the player
 * answers them; without it they are answered automatically, as before. */
void cellMsgDialog_set_ui(u32 (*pad)(int on));

/* One entry of a system list (UTF-8): two lines and a date at the right. */
#define MSGDIALOG_ROWS 6       /* on the screen at once */
typedef struct { char line[2][192], date[32]; } CellMsgDialogRow;

typedef struct {
    int  open;
    u32  type;
    int  cursor;               /* yes/no: 0 = yes, 1 = no */
    u32  bars, value[2];       /* percent */
    char bar_msg[2][256];
    char msg[1024];            /* UTF-8 */
    int  list, rows, top;      /* cellMsgDialog_choose: `rows` entries, row[0] is entry `top`, cursor counts entries */
    CellMsgDialogRow row[MSGDIALOG_ROWS];
} CellMsgDialogView;
/* What to draw now. Returns a number that changes whenever the picture does. */
u32 cellMsgDialog_view(CellMsgDialogView* v);

/* A yes/no question of the system itself (UTF-8, cursor on "No"). Blocks the
 * calling thread; returns CELL_MSGDIALOG_BUTTON_YES or _NO as the player
 * answered, else _ESCAPE: cancelled, another dialog is open, or nobody drew it.
 * MSGDIALOG_ANSWER=yes answers "yes", any other value "no". */
s32 cellMsgDialog_ask(const char* utf8);

/* A list of the system itself, blocking like cellMsgDialog_ask. Returns the
 * chosen entry, -1 when the player went back, -2 when it could not be shown. */
s32 cellMsgDialog_choose(const char* title, const CellMsgDialogRow* rows, int n, int start);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_CELL_MSGDIALOG_H */
