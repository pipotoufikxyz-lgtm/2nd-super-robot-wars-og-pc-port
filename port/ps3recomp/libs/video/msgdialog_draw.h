#ifndef PS3RECOMP_MSGDIALOG_DRAW_H
#define PS3RECOMP_MSGDIALOG_DRAW_H
#include "../system/cellMsgDialog.h"
#define MSGDIALOG_W 1280
#define MSGDIALOG_H 720
/* Fills `out` (MSGDIALOG_W * MSGDIALOG_H, premultiplied RGBA). Present thread only. */
int msgdialog_draw(const CellMsgDialogView* v, unsigned* out);
#endif
