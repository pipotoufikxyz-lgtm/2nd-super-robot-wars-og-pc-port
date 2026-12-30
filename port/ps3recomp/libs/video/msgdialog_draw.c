/*
 * msgdialog_draw.c -- the picture of a cellMsgDialog.
 *
 * Fills a 1280x720 RGBA buffer (premultiplied, to be blended ONE/INV_SRC_ALPHA
 * over the title's frame) with the system dialog. The console's own font is
 * used when PS3_DEV_FLASH has it, otherwise a Windows Japanese font.
 */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "msgdialog_draw.h"

#define W MSGDIALOG_W
#define H MSGDIALOG_H

static HFONT make_font(int px)
{
    static int have_font = -1;
    if (have_font < 0) {
        have_font = 0;
        const char* root = getenv("PS3_DEV_FLASH");
        if (root) {
            char p[1024];
            snprintf(p, sizeof p, "%s\\data\\font\\SCE-PS3-NR-R-JPN.TTF", root);
            have_font = AddFontResourceExA(p, FR_PRIVATE, 0) > 0;
        }
        if (!have_font) printf("[cellMsgDialog] console font not found, using Yu Gothic UI\n");
    }
    return CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                       have_font ? L"SCE-PS3 NewRodin JPN Regular" : L"Yu Gothic UI");
}

/* One line, centred on (cx, cy). */
static void text(HDC dc, HFONT f, int cx, int cy, const char* s, int len, COLORREF col)
{
    wchar_t w[1024];
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, w, 1024);
    if (n <= 0) return;
    SIZE sz;
    SelectObject(dc, f);
    SetTextColor(dc, col);
    GetTextExtentPoint32W(dc, w, n, &sz);
    TextOutW(dc, cx - sz.cx / 2, cy - sz.cy / 2, w, n);
}

static void box(HDC dc, int l, int t, int r, int b, COLORREF col)
{
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(col);
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

/* One line inside l..r, cut with "..." when it is too long. */
static void line(HDC dc, HFONT f, int l, int r, int y, const char* s, UINT align, COLORREF col)
{
    wchar_t w[256];
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 256) <= 0) return;
    RECT rc = { l, y, r, y + 34 };
    SelectObject(dc, f);
    SetTextColor(dc, col);
    DrawTextW(dc, w, -1, &rc, align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

/* cellMsgDialog_choose: title, up to MSGDIALOG_ROWS entries, the buttons. */
static void list(HDC dc, HFONT big, HFONT small_, const CellMsgDialogView* v)
{
    extern s32 cellSysutil_enter_button(void);   /* 0 circle, 1 cross */
    const COLORREF white = RGB(255, 255, 255), dim = RGB(150, 150, 150);
    line(dc, big, 120, 900, 50, v->msg, DT_LEFT, white);
    if (v->rows) {
        char at[32];
        snprintf(at, sizeof at, "%d / %d", v->cursor + 1, v->rows);
        line(dc, small_, 900, 1160, 50, at, DT_RIGHT, dim);
    }
    box(dc, 100, 90, 1180, 92, white);
    for (int i = 0; i < MSGDIALOG_ROWS && v->top + i < v->rows; i++) {
        const int y = 102 + 92 * i, on = v->top + i == v->cursor;
        if (on) box(dc, 100, y, 1180, y + 84, RGB(24, 64, 120));
        line(dc, big, 120, 920, y + 8, v->row[i].line[0], DT_LEFT, on ? white : dim);
        line(dc, small_, 120, 1160, y + 44, v->row[i].line[1], DT_LEFT, on ? white : dim);
        line(dc, small_, 930, 1160, y + 8, v->row[i].date, DT_RIGHT, on ? white : dim);
    }
    if (!v->rows) line(dc, big, 120, 1160, 340, "There is no save data.", DT_CENTER, white);
    line(dc, small_, 120, 1160, 666, cellSysutil_enter_button()
         ? "\xC3\x97 Select     \xE2\x97\x8B Back" : "\xE2\x97\x8B Select     \xC3\x97 Back", DT_RIGHT, white);
}

int msgdialog_draw(const CellMsgDialogView* v, unsigned* out)
{
    static HDC dc;
    static unsigned* bits;
    static HFONT big, small_;
    if (!dc) {
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(NULL);
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, NULL, 0);
        if (!dc || !bm) return 0;
        SelectObject(dc, bm);
        SetBkMode(dc, TRANSPARENT);
        big = make_font(22); small_ = make_font(16);
    }
    memset(bits, 0, W * H * 4);
    const COLORREF white = RGB(255, 255, 255), dim = RGB(110, 110, 110);

    if (v->list) { list(dc, big, small_, v); goto done; }
    int lines = 1;
    for (const char* p = v->msg; *p; p++) lines += *p == '\n';
    int y = 372 - 24 * (lines - 1);
    for (const char* p = v->msg;; y += 24) {
        const char* e = strchr(p, '\n');
        text(dc, big, W / 2, y, p, e ? (int)(e - p) : (int)strlen(p), white);
        if (!e) break;
        p = e + 1;
    }
    if (v->bars) {
        for (u32 i = 0; i < v->bars && i < 2; i++) {
            const int by = 422 + 50 * (int)i, x = 240 + 8 * (int)(v->value[i] > 100 ? 100 : v->value[i]);
            text(dc, small_, W / 2, by, v->bar_msg[i], (int)strlen(v->bar_msg[i]), white);
            box(dc, 240, by + 19, 1040, by + 23, RGB(64, 0, 0));
            box(dc, 240, by + 19, x, by + 23, white);
        }
    } else if (v->type & 0x30) {
        box(dc, 40, 400, 1240, 402, white);
        if ((v->type & 0x30) == 0x10) {
            text(dc, big, 602, 435, "Yes", 3, v->cursor ? dim : white);
            text(dc, big, 737, 435, "No", 2, v->cursor ? white : dim);
        } else {
            text(dc, big, 654, 435, "OK", 2, white);
        }
    }
done:
    GdiFlush();

    /* GDI gives 0x00RRGGBB on black. The frame below shows through at 15%. */
    for (int i = 0; i < W * H; i++) {
        const unsigned c = bits[i], r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
        const unsigned m = r > g ? (r > b ? r : b) : (g > b ? g : b);
        out[i] = r | g << 8 | b << 16 | (217 + m * 38 / 255) << 24;
    }
    return 1;
}
#endif
