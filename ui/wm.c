#include <stdint.h>
#include "font8x16.h"
#include "wm.h"
#include "gfx.h"
#include "ui.h"
#include "apps.h"
#include "editor.h"
#include "explorer.h"
#include "console.h"
#include "keyboard.h"
#include "sched.h"
#include "heap.h"
#include "pmm.h"
#include "idt.h"
#include "rtc.h"

#define BAR_H        30
#define TB_H         30
#define WIN_MAX      16
#define EVQ          64
#define SHADOW       10
#define MENU_W       220
#define MENU_ITEM_H  30
#define MENU_ITEMS   4
#define BAR_BTN_X    112
#define BAR_BTN_CHARS 18

#define TITLE_ON     0x00EEF0F5
#define TITLE_OFF    0x00E4E7EE
#define TITLE_LINE   0x00D2D8E3
#define WIN_BORDER   0x00BFC8D8
#define BAR_TINT     0x00F5F7FB
#define CLOSE_ON     0x00FF5F57
#define CLOSE_OFF    0x00C4C8D2

struct WINDOW {
    int X;
    int Y;
    int CW;
    int CH;
    int Seq;
    char Title[48];
    GFX_SURFACE *Surf;
    int TaskId;
    int Killable;
    int CloseAsked;
    uint64_t CloseAskTick;
    WM_EVENT Q[EVQ];
    volatile uint32_t QHead;
    volatile uint32_t QTail;
    SEMAPHORE Sem;
};

static WINDOW *Wins[WIN_MAX];
static int WinCount;
static int NextSeq;
static int CascadeStep;
static MUTEX WmMutex;
static volatile int Active;

static uint32_t *Bk;
static uint32_t *Wall;
static uint32_t *TmpA;
static uint32_t *TmpB;
static uint32_t WallPages;
static uint32_t TmpPages;
static int SW;
static int SH;
static int CX0;
static int CY0;
static int CX1;
static int CY1;

static volatile int DirtyOn;
static int DX0;
static int DY0;
static int DX1;
static int DY1;

static int MenuOpen;
static int MenuHover;
static int BarHover;
static WINDOW *CloseHover;
static WINDOW *DragWin;
static WINDOW *CaptureWin;
static int DragOX;
static int DragOY;
static int QuitFlag;
static int IconSel;
static int IconLast;
static uint64_t IconLastTick;
static WINDOW *MoveWin;
static int MoveX;
static int MoveY;

static char BarMsg[48];
static uint64_t BarMsgUntil;
static char ClockText[24];

static int BarCount;
static WINDOW *BarOrder[WIN_MAX];
static int BarX[WIN_MAX];
static int BarW[WIN_MAX];

static int
StrLength(const char *s)
{
    int n = 0;

    while (s[n]) {
        n++;
    }

    return n;
}

static void
StrCopyN(char *Dst, const char *Src, int Max)
{
    int i = 0;

    while (Src[i] && i < Max - 1) {
        Dst[i] = Src[i];
        i++;
    }

    Dst[i] = 0;
}

static void
CopyPix(uint32_t *Dst, const uint32_t *Src, uint64_t Count)
{
    __asm__ __volatile__("rep movsl" : "+D"(Dst), "+S"(Src), "+c"(Count) : : "memory");
}

static uint32_t
Mix(uint32_t A, uint32_t B, uint32_t T)
{
    uint32_t U = 255 - T;
    uint32_t R = (((A >> 16) & 255) * U + ((B >> 16) & 255) * T + 127) / 255;
    uint32_t G = (((A >> 8) & 255) * U + ((B >> 8) & 255) * T + 127) / 255;
    uint32_t Bl = ((A & 255) * U + (B & 255) * T + 127) / 255;

    return (R << 16) | (G << 8) | Bl;
}

static void
Put(int x, int y, uint32_t Color)
{
    Bk[(uint64_t)y * Stride + (uint64_t)x] = Color;
}

static void
Blend(int x, int y, int w, int h, uint32_t Color, uint32_t Alpha)
{
    int X0 = x < CX0 ? CX0 : x;
    int Y0 = y < CY0 ? CY0 : y;
    int X1 = x + w > CX1 ? CX1 : x + w;
    int Y1 = y + h > CY1 ? CY1 : y + h;

    for (int row = Y0; row < Y1; row++) {
        uint32_t *Line = Bk + (uint64_t)row * Stride;

        for (int col = X0; col < X1; col++) {
            Line[col] = Mix(Line[col], Color, Alpha);
        }
    }
}

#define ICON_COUNT 3
#define ICON_X     28
#define ICON_Y     (BAR_H + 24)
#define ICON_STEP  104
#define ICON_TILE  64

static const char *
IconLabel(int Index)
{
    switch (Index) {
    case 0:
        return "Explorer";
    case 1:
        return "Open or run";
    default:
        return "System";
    }
}

static int
IconAt(int mx, int my)
{
    for (int i = 0; i < ICON_COUNT; i++) {
        int Y = ICON_Y + i * ICON_STEP;

        if (mx >= ICON_X - 12 && mx < ICON_X + ICON_TILE + 12 && my >= Y - 6 && my < Y + ICON_TILE + 30) {
            return i;
        }
    }

    return -1;
}

static void
RoundBox(int x, int y, int w, int h, int r, uint32_t Color, uint32_t Alpha)
{
    for (int row = 0; row < h; row++) {
        int Inset = 0;

        if (row < r || row >= h - r) {
            int dy = row < r ? r - row - 1 : row - (h - r);

            while ((r - Inset) * (r - Inset) + dy * dy > r * r && Inset < r) {
                Inset++;
            }
        }

        Blend(x + Inset, y + row, w - 2 * Inset, 1, Color, Alpha);
    }
}

static void
PaintIconSelection(void)
{
    if (IconSel < 0) {
        return;
    }

    int Y = ICON_Y + IconSel * ICON_STEP;

    RoundBox(ICON_X - 12, Y - 6, ICON_TILE + 24, ICON_TILE + 36, 10, 0x00FFFFFF, 46);
}

static void
Glyph(int x, int y, char Ch, uint32_t Color)
{
    if (Ch < FONT_FIRST_CHAR || Ch > FONT_LAST_CHAR) {
        return;
    }

    const uint8_t *G = Font8x16[Ch - FONT_FIRST_CHAR];

    for (int row = 0; row < FONT_HEIGHT; row++) {
        int PY = y + row;

        if (PY < CY0 || PY >= CY1) {
            continue;
        }

        for (int col = 0; col < FONT_WIDTH; col++) {
            int PX = x + col;

            if (PX < CX0 || PX >= CX1) {
                continue;
            }

            if (G[row] & (0x80 >> col)) {
                Put(PX, PY, Color);
            }
        }
    }
}

static void
Text(int x, int y, const char *s, uint32_t Color, int MaxChars)
{
    int n = StrLength(s);

    if (n > MaxChars) {
        n = MaxChars;
    }

    for (int i = 0; i < n; i++) {
        Glyph(x + i * FONT_WIDTH, y, s[i], Color);
    }
}

static void
Disc(int cx, int cy, int r, uint32_t Color)
{
    int R2 = r * r;

    for (int y = cy - r - 1; y <= cy + r + 1; y++) {
        if (y < CY0 || y >= CY1) {
            continue;
        }

        for (int x = cx - r - 1; x <= cx + r + 1; x++) {
            if (x < CX0 || x >= CX1) {
                continue;
            }

            int dx = x - cx;
            int dy = y - cy;
            int d2 = dx * dx + dy * dy;

            if (d2 <= R2) {
                Put(x, y, Color);
            } else if (d2 <= R2 + 2 * r + 1) {
                Put(x, y, Mix(Bk[(uint64_t)y * Stride + (uint64_t)x], Color, 110));
            }
        }
    }
}

static void
BlurLine(const uint32_t *Src, uint32_t *Dst, int N, int Step, int R)
{
    int Sr = 0;
    int Sg = 0;
    int Sb = 0;
    int Cnt = 2 * R + 1;

    for (int i = -R; i <= R; i++) {
        int Idx = i < 0 ? 0 : (i >= N ? N - 1 : i);
        uint32_t P = Src[Idx * Step];

        Sr += (int)((P >> 16) & 255);
        Sg += (int)((P >> 8) & 255);
        Sb += (int)(P & 255);
    }

    for (int i = 0; i < N; i++) {
        Dst[i * Step] = ((uint32_t)(Sr / Cnt) << 16) | ((uint32_t)(Sg / Cnt) << 8) | (uint32_t)(Sb / Cnt);

        int Add = i + R + 1;
        int Sub = i - R;

        if (Add >= N) {
            Add = N - 1;
        }
        if (Sub < 0) {
            Sub = 0;
        }

        uint32_t Pa = Src[Add * Step];
        uint32_t Ps = Src[Sub * Step];

        Sr += (int)((Pa >> 16) & 255) - (int)((Ps >> 16) & 255);
        Sg += (int)((Pa >> 8) & 255) - (int)((Ps >> 8) & 255);
        Sb += (int)(Pa & 255) - (int)(Ps & 255);
    }
}

static void
Invalidate(int x, int y, int w, int h)
{
    int X1 = x + w;
    int Y1 = y + h;

    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (X1 > SW) {
        X1 = SW;
    }
    if (Y1 > SH) {
        Y1 = SH;
    }

    if (X1 <= x || Y1 <= y) {
        return;
    }

    PreemptDisable();

    if (!DirtyOn) {
        DX0 = x;
        DY0 = y;
        DX1 = X1;
        DY1 = Y1;
        DirtyOn = 1;
    } else {
        if (x < DX0) {
            DX0 = x;
        }
        if (y < DY0) {
            DY0 = y;
        }
        if (X1 > DX1) {
            DX1 = X1;
        }
        if (Y1 > DY1) {
            DY1 = Y1;
        }
    }

    PreemptEnable();
}

static void
InvalidateBounds(const WINDOW *W)
{
    Invalidate(W->X - SHADOW, W->Y - SHADOW, W->CW + 2 + 2 * SHADOW, TB_H + W->CH + 1 + 2 * SHADOW + 4);
}

static void
InvalidateBar(void)
{
    Invalidate(0, 0, SW, BAR_H);
}

static int
MenuHeight(void)
{
    return 6 + MENU_ITEMS * MENU_ITEM_H + 10 + 6;
}

static int
MenuItemY(int Index)
{
    return BAR_H + 6 + Index * MENU_ITEM_H + (Index == MENU_ITEMS - 1 ? 10 : 0);
}

static void
InvalidateMenu(void)
{
    Invalidate(8, BAR_H, MENU_W + 2, MenuHeight() + 2);
}

static int
MenuItemAt(int mx, int my)
{
    if (mx < 8 || mx >= 8 + MENU_W) {
        return -1;
    }

    for (int i = 0; i < MENU_ITEMS; i++) {
        int Y = MenuItemY(i);

        if (my >= Y && my < Y + MENU_ITEM_H) {
            return i;
        }
    }

    return -1;
}

static int
InMenuPanel(int mx, int my)
{
    return mx >= 8 && mx < 8 + MENU_W && my >= BAR_H && my < BAR_H + MenuHeight();
}

static const char *
MenuLabel(int Index)
{
    switch (Index) {
    case 0:
        return "Explorer";
    case 1:
        return "Open or run...";
    case 2:
        return "System monitor";
    default:
        return "Quit desktop";
    }
}

static void
BarLayout(void)
{
    BarCount = 0;

    for (int i = 0; i < WinCount; i++) {
        WINDOW *W = Wins[i];
        int Pos = BarCount;

        while (Pos > 0 && BarOrder[Pos - 1]->Seq > W->Seq) {
            BarOrder[Pos] = BarOrder[Pos - 1];
            Pos--;
        }

        BarOrder[Pos] = W;
        BarCount++;
    }

    int x = BAR_BTN_X;

    for (int i = 0; i < BarCount; i++) {
        int Chars = StrLength(BarOrder[i]->Title);

        if (Chars > BAR_BTN_CHARS) {
            Chars = BAR_BTN_CHARS;
        }

        BarX[i] = x;
        BarW[i] = Chars * FONT_WIDTH + 28;
        x += BarW[i] + 6;
    }
}

static int
BarHit(int mx, int my)
{
    if (my >= BAR_H) {
        return -1;
    }

    if (mx >= 6 && mx < 100) {
        return 0;
    }

    BarLayout();

    for (int i = 0; i < BarCount; i++) {
        if (mx >= BarX[i] && mx < BarX[i] + BarW[i]) {
            return i + 1;
        }
    }

    return -2;
}

static WINDOW *
HitWindow(int mx, int my)
{
    for (int i = WinCount - 1; i >= 0; i--) {
        WINDOW *W = Wins[i];
        int OW = W->CW + 2;
        int OH = TB_H + W->CH + 1;

        if (mx >= W->X && mx < W->X + OW && my >= W->Y && my < W->Y + OH) {
            return W;
        }
    }

    return 0;
}

static int
InCloseBox(const WINDOW *W, int mx, int my)
{
    int dx = mx - (W->X + 16);
    int dy = my - (W->Y + TB_H / 2);

    return dx * dx + dy * dy <= 100;
}

static int
RowInset(int Row, int OH)
{
    static const int Inset[8] = {5, 3, 2, 1, 1, 0, 0, 0};

    if (Row < 8) {
        return Inset[Row];
    }

    if (Row >= OH - 8) {
        return Inset[OH - 1 - Row];
    }

    return 0;
}

static void
PaintShadow(int X, int Y, int OW, int OH)
{
    for (int k = 1; k <= SHADOW; k++) {
        uint32_t A = (uint32_t)(SHADOW - k + 1) * 3;
        int x = X - k;
        int y = Y - k + 4;
        int w = OW + 2 * k;
        int h = OH + 2 * k;

        Blend(x, y, w, 1, 0x00000000, A);
        Blend(x, y + h - 1, w, 1, 0x00000000, A);
        Blend(x, y + 1, 1, h - 2, 0x00000000, A);
        Blend(x + w - 1, y + 1, 1, h - 2, 0x00000000, A);
    }
}

static void
PaintWindow(WINDOW *W, int Focused)
{
    int OW = W->CW + 2;
    int OH = TB_H + W->CH + 1;
    int X = W->X;
    int Y = W->Y;

    if (X - SHADOW >= CX1 || X + OW + SHADOW <= CX0 || Y - SHADOW >= CY1 || Y + OH + SHADOW + 4 <= CY0) {
        return;
    }

    PaintShadow(X, Y, OW, OH);

    uint32_t TitleBg = Focused ? TITLE_ON : TITLE_OFF;

    for (int row = 0; row < OH; row++) {
        int PY = Y + row;

        if (PY < CY0 || PY >= CY1) {
            continue;
        }

        int Inset = RowInset(row, OH);
        int XS = X + Inset;
        int XE = X + OW - Inset;
        int A = XS < CX0 ? CX0 : XS;
        int B = XE > CX1 ? CX1 : XE;

        if (B <= A) {
            continue;
        }

        uint32_t *Line = Bk + (uint64_t)PY * Stride;

        if (row < TB_H) {
            uint32_t Color = TitleBg;

            if (row == 0) {
                Color = WIN_BORDER;
            } else if (row == TB_H - 1) {
                Color = TITLE_LINE;
            }

            for (int x = A; x < B; x++) {
                Line[x] = Color;
            }
        } else {
            int CRow = row - TB_H;

            if (CRow >= W->CH) {
                for (int x = A; x < B; x++) {
                    Line[x] = WIN_BORDER;
                }
            } else {
                int SA = X + 1 > A ? X + 1 : A;
                int SB = X + 1 + W->CW < B ? X + 1 + W->CW : B;

                if (SB > SA) {
                    CopyPix(Line + SA, W->Surf->Pix + (uint64_t)CRow * (uint64_t)W->Surf->W + (uint64_t)(SA - (X + 1)), (uint64_t)(SB - SA));
                }
            }
        }

        if (XS >= CX0 && XS < CX1) {
            Line[XS] = WIN_BORDER;
        }

        if (XE - 1 >= CX0 && XE - 1 < CX1) {
            Line[XE - 1] = WIN_BORDER;
        }
    }

    int Len = StrLength(W->Title);
    int Fit = (OW - 110) / FONT_WIDTH;

    if (Len > Fit) {
        Len = Fit;
    }

    if (Len > 0) {
        Text(X + (OW - Len * FONT_WIDTH) / 2, Y + 7, W->Title, Focused ? COL_TEXT : COL_DIM, Len);
    }

    Disc(X + 16, Y + TB_H / 2, 7, Focused ? CLOSE_ON : CLOSE_OFF);

    if (CloseHover == W) {
        Text(X + 12, Y + 7, "x", 0x007A1F1A, 1);
    }
}

static void
PaintBar(void)
{
    BarLayout();

    for (int y = 0; y < BAR_H; y++) {
        CopyPix(TmpA + (uint64_t)y * (uint64_t)SW, Bk + (uint64_t)y * Stride, (uint64_t)SW);
    }

    for (int y = 0; y < BAR_H; y++) {
        BlurLine(TmpA + (uint64_t)y * (uint64_t)SW, TmpB + (uint64_t)y * (uint64_t)SW, SW, 1, 14);
    }

    for (int x = CX0; x < CX1; x++) {
        BlurLine(TmpB + x, TmpA + x, BAR_H, SW, 4);
    }

    for (int y = 0; y < BAR_H; y++) {
        if (y < CY0 || y >= CY1) {
            continue;
        }

        for (int x = CX0; x < CX1; x++) {
            Put(x, y, Mix(TmpA[(uint64_t)y * (uint64_t)SW + (uint64_t)x], BAR_TINT, 150));
        }
    }

    Blend(0, BAR_H - 1, SW, 1, 0x008892A8, 70);

    if (MenuOpen || BarHover == 0) {
        Blend(6, 3, 94, BAR_H - 7, 0x00000000, MenuOpen ? 34 : 16);
    }

    Disc(21, BAR_H / 2, 6, COL_ACCENT);
    Disc(21, BAR_H / 2, 2, BAR_TINT);
    Text(35, 7, "Bloom", COL_TEXT, 5);
    Text(36, 7, "Bloom", COL_TEXT, 5);

    for (int i = 0; i < BarCount; i++) {
        int Top = (WinCount > 0 && Wins[WinCount - 1] == BarOrder[i]);

        if (Top) {
            Blend(BarX[i], 3, BarW[i], BAR_H - 7, 0x00000000, 30);
        } else if (BarHover == i + 1) {
            Blend(BarX[i], 3, BarW[i], BAR_H - 7, 0x00000000, 14);
        }

        Text(BarX[i] + 14, 7, BarOrder[i]->Title, COL_TEXT, BAR_BTN_CHARS);
    }

    int ClockW = StrLength(ClockText) * FONT_WIDTH;
    int ClockX = SW - 14 - ClockW;

    Text(ClockX, 7, ClockText, COL_TEXT, 24);

    if (BarMsg[0]) {
        int MsgW = StrLength(BarMsg) * FONT_WIDTH;

        Text(ClockX - 24 - MsgW, 7, BarMsg, COL_WARN, 47);
    }
}

static void
PaintMenu(void)
{
    int H = MenuHeight();

    Blend(8, BAR_H, MENU_W, H, 0x00FAFBFD, 238);
    Blend(8, BAR_H, MENU_W, 1, 0x00C5D0E2, 255);
    Blend(8, BAR_H + H - 1, MENU_W, 1, 0x00C5D0E2, 255);
    Blend(8, BAR_H, 1, H, 0x00C5D0E2, 255);
    Blend(8 + MENU_W - 1, BAR_H, 1, H, 0x00C5D0E2, 255);

    for (int i = 0; i < MENU_ITEMS; i++) {
        int Y = MenuItemY(i);

        if (i == MenuHover) {
            Blend(14, Y, MENU_W - 12, MENU_ITEM_H - 2, COL_ACCENT, 46);
        }

        if (i == MENU_ITEMS - 1) {
            Blend(18, Y - 6, MENU_W - 20, 1, 0x009AA3B5, 110);
        }

        Text(26, Y + 6, MenuLabel(i), COL_TEXT, 24);
    }
}

static void
Compose(int X0, int Y0, int X1, int Y1)
{
    if (X0 < 0) {
        X0 = 0;
    }
    if (Y0 < 0) {
        Y0 = 0;
    }
    if (X1 > SW) {
        X1 = SW;
    }
    if (Y1 > SH) {
        Y1 = SH;
    }

    if (X1 <= X0 || Y1 <= Y0) {
        return;
    }

    CX0 = X0;
    CY0 = Y0;
    CX1 = X1;
    CY1 = Y1;

    for (int y = Y0; y < Y1; y++) {
        CopyPix(Bk + (uint64_t)y * Stride + (uint64_t)X0, Wall + (uint64_t)y * Stride + (uint64_t)X0, (uint64_t)(X1 - X0));
    }

    PaintIconSelection();

    for (int i = 0; i < WinCount; i++) {
        PaintWindow(Wins[i], i == WinCount - 1);
    }

    if (Y0 < BAR_H) {
        PaintBar();
    }

    if (MenuOpen) {
        PaintMenu();
    }
}

static void
Post(WINDOW *W, int Type, int A, int B, int C)
{
    int Stored = 0;

    PreemptDisable();

    if (W->QHead - W->QTail < EVQ) {
        WM_EVENT *E = &W->Q[W->QHead % EVQ];

        E->Type = Type;
        E->A = A;
        E->B = B;
        E->C = C;
        W->QHead++;
        Stored = 1;
    }

    PreemptEnable();

    if (Stored) {
        SemPost(&W->Sem);
    }
}

static void
PostMove(WINDOW *W, int x, int y)
{
    int Stored = 0;

    PreemptDisable();

    if (W->QHead != W->QTail && W->Q[(W->QHead - 1) % EVQ].Type == WE_MOUSE_MOVE) {
        WM_EVENT *E = &W->Q[(W->QHead - 1) % EVQ];

        E->A = x;
        E->B = y;
    } else if (W->QHead - W->QTail < EVQ) {
        WM_EVENT *E = &W->Q[W->QHead % EVQ];

        E->Type = WE_MOUSE_MOVE;
        E->A = x;
        E->B = y;
        E->C = 0;
        W->QHead++;
        Stored = 1;
    }

    PreemptEnable();

    if (Stored) {
        SemPost(&W->Sem);
    }
}

static void
Raise(WINDOW *W)
{
    int Index = -1;

    for (int i = 0; i < WinCount; i++) {
        if (Wins[i] == W) {
            Index = i;
        }
    }

    if (Index < 0 || Index == WinCount - 1) {
        return;
    }

    WINDOW *Old = Wins[WinCount - 1];

    for (int i = Index; i < WinCount - 1; i++) {
        Wins[i] = Wins[i + 1];
    }

    Wins[WinCount - 1] = W;

    Post(Old, WE_FOCUS, 0, 0, 0);
    Post(W, WE_FOCUS, 1, 0, 0);
    InvalidateBounds(W);
    InvalidateBounds(Old);
    InvalidateBar();
}

static void
SetBarMessage(const char *Message)
{
    StrCopyN(BarMsg, Message, (int)sizeof(BarMsg));
    BarMsgUntil = TickCount + 3500;
    InvalidateBar();
}

void
WmPostMessage(const char *Text)
{
    if (Active) {
        SetBarMessage(Text);
    }
}

static void
CloseMenu(void)
{
    if (MenuOpen) {
        MenuOpen = 0;
        MenuHover = -1;
        InvalidateMenu();
        InvalidateBar();
    }
}

static void
RunMenu(int Item)
{
    switch (Item) {
    case 0:
        AppExplorer();
        break;
    case 1:
        AppOpenDialog();
        break;
    case 2:
        AppSystemMonitor();
        break;
    default:
        if (WinCount > 0) {
            SetBarMessage("Close all windows first");
        } else {
            QuitFlag = 1;
        }
        break;
    }
}

static void
InvalidateIcons(void)
{
    Invalidate(ICON_X - 14, ICON_Y - 8, ICON_TILE + 28, ICON_COUNT * ICON_STEP);
}

static void ForceClose(WINDOW *W);

static void
HandlePress(uint8_t Pressed, int mx, int my)
{
    if (MenuOpen) {
        int Item = MenuItemAt(mx, my);

        if (Item >= 0 && (Pressed & 1)) {
            CloseMenu();
            RunMenu(Item);
            return;
        }

        int OnButton = BarHit(mx, my) == 0;
        int Inside = InMenuPanel(mx, my);

        CloseMenu();

        if (OnButton || Inside) {
            return;
        }
    }

    int Bar = BarHit(mx, my);

    if (Bar != -1) {
        if (!(Pressed & 1)) {
            return;
        }

        if (Bar == 0) {
            MenuOpen = 1;
            MenuHover = -1;
            InvalidateMenu();
            InvalidateBar();
        } else if (Bar >= 1) {
            Raise(BarOrder[Bar - 1]);
        }

        return;
    }

    WINDOW *W = HitWindow(mx, my);

    if (!W) {
        if (Pressed & 1) {
            int Icon = IconAt(mx, my);

            if (Icon >= 0 && Icon == IconLast && TickCount - IconLastTick < 600) {
                IconLast = -1;
                RunMenu(Icon == 0 ? 0 : (Icon == 1 ? 1 : 2));
            } else {
                IconLast = Icon;
                IconLastTick = TickCount;
            }

            if (Icon != IconSel) {
                InvalidateIcons();
                IconSel = Icon;
                InvalidateIcons();
            }
        }

        return;
    }

    if (W != Wins[WinCount - 1]) {
        Raise(W);
    }

    int RX = mx - (W->X + 1);
    int RY = my - (W->Y + TB_H);

    if (my < W->Y + TB_H) {
        if (Pressed & 1) {
            if (InCloseBox(W, mx, my)) {
                if (W->Killable && W->CloseAsked && TickCount - W->CloseAskTick > 1200) {
                    ForceClose(W);
                } else {
                    W->CloseAsked = 1;
                    W->CloseAskTick = TickCount;
                    Post(W, WE_CLOSE, 0, 0, 0);
                }
            } else {
                DragWin = W;
                DragOX = mx - W->X;
                DragOY = my - W->Y;
            }
        }

        return;
    }

    if (RX >= 0 && RY >= 0 && RX < W->CW && RY < W->CH) {
        Post(W, WE_MOUSE_DOWN, RX, RY, Pressed & 3);
        CaptureWin = W;
    }
}

static void
UpdateHover(int mx, int my)
{
    int NewBar = -1;
    int NewMenu = -1;
    WINDOW *NewClose = 0;

    if (MenuOpen) {
        NewMenu = MenuItemAt(mx, my);
    }

    int Bar = BarHit(mx, my);

    if (Bar >= 0 && !(MenuOpen && InMenuPanel(mx, my))) {
        NewBar = Bar;
    }

    if (!(MenuOpen && InMenuPanel(mx, my)) && Bar == -1) {
        WINDOW *W = HitWindow(mx, my);

        if (W && InCloseBox(W, mx, my)) {
            NewClose = W;
        }
    }

    WINDOW *Under = 0;
    int UX = 0;
    int UY = 0;

    if (!(MenuOpen && InMenuPanel(mx, my)) && Bar == -1) {
        WINDOW *W = HitWindow(mx, my);

        if (W) {
            UX = mx - (W->X + 1);
            UY = my - (W->Y + TB_H);

            if (UX >= 0 && UY >= 0 && UX < W->CW && UY < W->CH) {
                Under = W;
            }
        }
    }

    if (MoveWin && MoveWin != Under) {
        PostMove(MoveWin, -1, -1);
        MoveWin = 0;
    }

    if (Under && (Under != MoveWin || UX != MoveX || UY != MoveY)) {
        PostMove(Under, UX, UY);
        MoveWin = Under;
        MoveX = UX;
        MoveY = UY;
    }

    if (NewBar != BarHover) {
        BarHover = NewBar;
        InvalidateBar();
    }

    if (NewMenu != MenuHover) {
        MenuHover = NewMenu;
        InvalidateMenu();
    }

    if (NewClose != CloseHover) {
        if (CloseHover) {
            Invalidate(CloseHover->X, CloseHover->Y, CloseHover->CW + 2, TB_H);
        }

        CloseHover = NewClose;

        if (CloseHover) {
            Invalidate(CloseHover->X, CloseHover->Y, CloseHover->CW + 2, TB_H);
        }
    }
}

static void
MoveDragged(int mx, int my)
{
    WINDOW *W = DragWin;
    int OW = W->CW + 2;
    int NX = mx - DragOX;
    int NY = my - DragOY;

    if (NX < 80 - OW) {
        NX = 80 - OW;
    }
    if (NX > SW - 80) {
        NX = SW - 80;
    }
    if (NY < BAR_H) {
        NY = BAR_H;
    }
    if (NY > SH - TB_H) {
        NY = SH - TB_H;
    }

    if (NX == W->X && NY == W->Y) {
        return;
    }

    InvalidateBounds(W);
    W->X = NX;
    W->Y = NY;
    InvalidateBounds(W);
}

static void
HandleMouse(uint8_t Pressed, uint8_t Held)
{
    int mx = UiMouseX;
    int my = UiMouseY;

    MutexLock(&WmMutex);

    if (DragWin) {
        if (Held & 1) {
            MoveDragged(mx, my);
        } else {
            DragWin = 0;
        }
    }

    if (CaptureWin && !(Held & 3)) {
        Post(CaptureWin, WE_MOUSE_UP, mx - (CaptureWin->X + 1), my - (CaptureWin->Y + TB_H), 0);
        CaptureWin = 0;
    }

    if (!DragWin) {
        UpdateHover(mx, my);
    }

    if (Pressed & 3) {
        HandlePress(Pressed, mx, my);
        UpdateHover(mx, my);
    }

    MutexUnlock(&WmMutex);
}

static int
RouteKey(int Key)
{
    int Quit = 0;

    MutexLock(&WmMutex);

    if (MenuOpen && Key == 27) {
        CloseMenu();
    } else if (WinCount == 0) {
        if (Key == 27) {
            Quit = 1;
        }
    } else {
        Post(Wins[WinCount - 1], WE_KEY, Key, 0, 0);
    }

    MutexUnlock(&WmMutex);
    return Quit;
}

static void
Glow(int cx, int cy, int R, uint32_t Color, int Strength)
{
    int R2 = R * R;

    for (int y = cy - R; y <= cy + R; y++) {
        if (y < 0 || y >= SH) {
            continue;
        }

        for (int x = cx - R; x <= cx + R; x++) {
            if (x < 0 || x >= SW) {
                continue;
            }

            int dx = x - cx;
            int dy = y - cy;
            int d2 = dx * dx + dy * dy;

            if (d2 >= R2) {
                continue;
            }

            int T = 255 - (d2 * 255) / R2;
            int A = (T * T / 255) * Strength / 255;
            uint64_t Index = (uint64_t)y * Stride + (uint64_t)x;

            Wall[Index] = Mix(Wall[Index], Color, (uint32_t)A);
        }
    }
}

static void
BakeIcons(void)
{
    uint32_t *Saved = Bk;
    int SX0 = CX0;
    int SY0 = CY0;
    int SX1 = CX1;
    int SY1 = CY1;

    Bk = Wall;
    CX0 = 0;
    CY0 = 0;
    CX1 = SW;
    CY1 = SH;

    for (int i = 0; i < ICON_COUNT; i++) {
        int X = ICON_X;
        int Y = ICON_Y + i * ICON_STEP;

        RoundBox(X - 2, Y - 1, ICON_TILE + 4, ICON_TILE + 6, 14, 0x00000000, 40);
        RoundBox(X, Y, ICON_TILE, ICON_TILE, 14, 0x00F3F5F9, 244);

        if (i == 0) {
            RoundBox(X + 12, Y + 16, 20, 8, 3, COL_FOLDER, 255);
            RoundBox(X + 12, Y + 21, 40, 28, 4, COL_FOLDER, 255);
            Blend(X + 12, Y + 27, 40, 2, COL_FOLDER_DK, 255);
        } else if (i == 1) {
            RoundBox(X + 17, Y + 11, 30, 42, 4, 0x00FFFFFF, 255);
            Blend(X + 17, Y + 11, 30, 1, 0x00B8C2D6, 255);
            Blend(X + 17, Y + 52, 30, 1, 0x00B8C2D6, 255);
            Blend(X + 17, Y + 11, 1, 42, 0x00B8C2D6, 255);
            Blend(X + 46, Y + 11, 1, 42, 0x00B8C2D6, 255);

            for (int l = 0; l < 5; l++) {
                Blend(X + 23, Y + 20 + l * 6, l == 4 ? 12 : 18, 2, COL_ACCENT, 255);
            }
        } else {
            RoundBox(X + 10, Y + 14, 44, 30, 4, 0x003C4A66, 255);
            RoundBox(X + 13, Y + 17, 38, 24, 2, 0x006FA8E8, 255);
            Blend(X + 26, Y + 44, 12, 6, 0x003C4A66, 255);
            RoundBox(X + 20, Y + 50, 24, 3, 1, 0x003C4A66, 255);
            Blend(X + 18, Y + 32, 6, 6, 0x00FFFFFF, 220);
            Blend(X + 27, Y + 26, 6, 12, 0x00FFFFFF, 220);
            Blend(X + 36, Y + 21, 6, 17, 0x00FFFFFF, 220);
        }

        const char *Label = IconLabel(i);
        int LW = StrLength(Label) * FONT_WIDTH;
        int LX = X + (ICON_TILE - LW) / 2;

        Text(LX + 1, Y + ICON_TILE + 9, Label, 0x000E1226, 20);
        Text(LX, Y + ICON_TILE + 8, Label, 0x00FFFFFF, 20);
    }

    Bk = Saved;
    CX0 = SX0;
    CY0 = SY0;
    CX1 = SX1;
    CY1 = SY1;
}

static void
BuildWallpaper(void)
{
    for (int y = 0; y < SH; y++) {
        for (int x = 0; x < SW; x++) {
            uint32_t T = (uint32_t)((x * 255 / SW + y * 255 / SH) / 2);

            Wall[(uint64_t)y * Stride + (uint64_t)x] = Mix(0x001B2340, 0x004C5F8E, T);
        }
    }

    Glow(SW * 22 / 100, SH * 72 / 100, SH * 55 / 100, 0x00E58AB4, 150);
    Glow(SW * 78 / 100, SH * 28 / 100, SH * 60 / 100, 0x004DB6C8, 140);
    Glow(SW * 50 / 100, SH * 95 / 100, SH * 50 / 100, 0x008F7DF2, 130);
    BakeIcons();
}

static void
TwoDigits(char *Out, int Value)
{
    Out[0] = (char)('0' + (Value / 10) % 10);
    Out[1] = (char)('0' + Value % 10);
}

static void
UpdateClock(void)
{
    RTC_TIME T;
    char Text[24];

    RtcNow(&T);

    TwoDigits(&Text[0], T.Day);
    Text[2] = '.';
    TwoDigits(&Text[3], T.Month);
    Text[5] = ' ';
    Text[6] = ' ';
    TwoDigits(&Text[7], T.Hour);
    Text[9] = ':';
    TwoDigits(&Text[10], T.Minute);
    Text[12] = 0;

    int Same = 1;

    for (int i = 0; i < 13; i++) {
        if (Text[i] != ClockText[i]) {
            Same = 0;
        }
    }

    if (!Same) {
        for (int i = 0; i < 13; i++) {
            ClockText[i] = Text[i];
        }

        MutexLock(&WmMutex);
        InvalidateBar();
        MutexUnlock(&WmMutex);
    }
}

static void
Present(int CursorMoved)
{
    int X0 = 0;
    int Y0 = 0;
    int X1 = 0;
    int Y1 = 0;
    int Have = 0;

    PreemptDisable();

    if (DirtyOn) {
        X0 = DX0;
        Y0 = DY0;
        X1 = DX1;
        Y1 = DY1;
        DirtyOn = 0;
        Have = 1;
    }

    PreemptEnable();

    if (!Have && !CursorMoved) {
        return;
    }

    GfxBegin();

    if (Have) {
        if (Y0 < BAR_H) {
            X0 = 0;
            X1 = SW;
            Y0 = 0;

            if (Y1 < BAR_H) {
                Y1 = BAR_H;
            }
        }

        MutexLock(&WmMutex);
        Compose(X0, Y0, X1, Y1);
        MutexUnlock(&WmMutex);
        GfxMarkDirty(X0, Y0, X1 - X0, Y1 - Y0);
    }

    UiCursorPrepare();
    GfxEnd();
}

static void
CollectSurfaceDirt(void)
{
    MutexLock(&WmMutex);

    for (int i = 0; i < WinCount; i++) {
        WINDOW *W = Wins[i];
        int X0;
        int Y0;
        int X1;
        int Y1;

        if (GfxSurfaceTakeDirty(W->Surf, &X0, &Y0, &X1, &Y1)) {
            Invalidate(W->X + 1 + X0, W->Y + TB_H + Y0, X1 - X0, Y1 - Y0);
        }
    }

    MutexUnlock(&WmMutex);
}

int
DesktopActive(void)
{
    return Active;
}

int
WmWindowCount(void)
{
    return WinCount;
}

void
WmMaxClient(int *W, int *H)
{
    *W = SW - 60;
    *H = SH - BAR_H - TB_H - 40;
}

int
WmSpawn(const char *Name, WM_ENTRY Entry, void *Arg)
{
    return TaskCreate(Name, Entry, Arg, 0, 0) >= 0 ? 0 : -1;
}

WINDOW *
WmCreate(const char *Title, int ClientW, int ClientH)
{
    if (!Active) {
        return 0;
    }

    int MaxW;
    int MaxH;

    WmMaxClient(&MaxW, &MaxH);

    if (ClientW > MaxW) {
        ClientW = MaxW;
    }
    if (ClientH > MaxH) {
        ClientH = MaxH;
    }
    if (ClientW < 120) {
        ClientW = 120;
    }
    if (ClientH < 60) {
        ClientH = 60;
    }

    WINDOW *W = (WINDOW *)kzalloc(sizeof(WINDOW));

    if (!W) {
        return 0;
    }

    W->Surf = GfxSurfaceCreate(ClientW, ClientH, COL_BG);

    if (!W->Surf) {
        kfree(W);
        return 0;
    }

    StrCopyN(W->Title, Title, (int)sizeof(W->Title));
    W->CW = ClientW;
    W->CH = ClientH;
    W->TaskId = TaskCurrentId();
    W->Killable = TaskLocalGet(3) != 0;
    SemInit(&W->Sem, 0);

    MutexLock(&WmMutex);

    if (WinCount >= WIN_MAX) {
        MutexUnlock(&WmMutex);
        GfxSurfaceDestroy(W->Surf);
        kfree(W);
        return 0;
    }

    int OW = ClientW + 2;
    int OH = TB_H + ClientH + 1;
    int X = 130 + CascadeStep * 34;
    int Y = BAR_H + 24 + CascadeStep * 30;

    CascadeStep = (CascadeStep + 1) % 8;

    if (X + OW > SW) {
        X = SW - OW;
    }
    if (X < 0) {
        X = 0;
    }
    if (Y + OH > SH) {
        Y = SH - OH;
    }
    if (Y < BAR_H) {
        Y = BAR_H;
    }

    W->X = X;
    W->Y = Y;
    W->Seq = ++NextSeq;

    if (WinCount > 0) {
        Post(Wins[WinCount - 1], WE_FOCUS, 0, 0, 0);
    }

    Wins[WinCount++] = W;
    Post(W, WE_FOCUS, 1, 0, 0);
    GfxSetTarget(W->Surf);
    InvalidateBounds(W);
    InvalidateBar();

    MutexUnlock(&WmMutex);
    return W;
}

static void
RemoveLocked(WINDOW *W)
{
    int Index = -1;

    for (int i = 0; i < WinCount; i++) {
        if (Wins[i] == W) {
            Index = i;
        }
    }

    if (Index >= 0) {
        int WasTop = Index == WinCount - 1;

        InvalidateBounds(W);

        for (int i = Index; i < WinCount - 1; i++) {
            Wins[i] = Wins[i + 1];
        }

        WinCount--;
        Wins[WinCount] = 0;

        if (WasTop && WinCount > 0) {
            Post(Wins[WinCount - 1], WE_FOCUS, 1, 0, 0);
            InvalidateBounds(Wins[WinCount - 1]);
        }

        InvalidateBar();
    }

    if (DragWin == W) {
        DragWin = 0;
    }
    if (CaptureWin == W) {
        CaptureWin = 0;
    }
    if (CloseHover == W) {
        CloseHover = 0;
    }
    if (MoveWin == W) {
        MoveWin = 0;
    }

    GfxSurfaceDestroy(W->Surf);
    kfree(W);
}

static void
ForceClose(WINDOW *W)
{
    int Id = W->TaskId;

    TaskKill(Id);

    for (int i = WinCount - 1; i >= 0; i--) {
        if (Wins[i]->TaskId == Id) {
            RemoveLocked(Wins[i]);
        }
    }
}

void
WmDestroy(WINDOW *W)
{
    if (!W) {
        return;
    }

    GfxSetTarget(0);

    MutexLock(&WmMutex);
    RemoveLocked(W);
    MutexUnlock(&WmMutex);
}

void
WmDestroyOwned(int TaskId, WINDOW *Keep)
{
    MutexLock(&WmMutex);

    for (int i = WinCount - 1; i >= 0; i--) {
        if (Wins[i]->TaskId == TaskId && Wins[i] != Keep) {
            RemoveLocked(Wins[i]);
        }
    }

    MutexUnlock(&WmMutex);
}

GFX_SURFACE *
WmSurface(WINDOW *W)
{
    return W->Surf;
}

int
WmWait(WINDOW *W, WM_EVENT *Ev, uint32_t TimeoutMs)
{
    if (!SemWaitTimeout(&W->Sem, TimeoutMs)) {
        return 0;
    }

    PreemptDisable();
    *Ev = W->Q[W->QTail % EVQ];
    W->QTail++;
    PreemptEnable();

    return 1;
}

void
WmSetTitle(WINDOW *W, const char *Title)
{
    MutexLock(&WmMutex);
    StrCopyN(W->Title, Title, (int)sizeof(W->Title));
    Invalidate(W->X, W->Y, W->CW + 2, TB_H);
    InvalidateBar();
    MutexUnlock(&WmMutex);
}

static const char *
BaseName(const char *Path)
{
    const char *Last = Path;

    for (const char *p = Path; *p; p++) {
        if (*p == '/' || *p == ':') {
            Last = p + 1;
        }
    }

    return Last;
}

void
DesktopRun(const char *OpenPath)
{
    if (Active) {
        return;
    }

    UiInit();

    SW = (int)UiW;
    SH = (int)UiH;
    Bk = GfxBackBuffer();

    if (!Bk || SW < 640 || SH < 400) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("The desktop needs a back buffer and a screen of at least 640x400\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    WallPages = (uint32_t)(((uint64_t)Stride * (uint64_t)SH * 4 + 4095) / 4096);
    TmpPages = (uint32_t)(((uint64_t)SW * BAR_H * 4 + 4095) / 4096);
    Wall = (uint32_t *)AllocPages(WallPages);
    TmpA = (uint32_t *)AllocPages(TmpPages);
    TmpB = (uint32_t *)AllocPages(TmpPages);

    if (!Wall || !TmpA || !TmpB) {
        if (Wall) {
            FreePageRun(Wall, WallPages);
        }
        if (TmpA) {
            FreePageRun(TmpA, TmpPages);
        }
        if (TmpB) {
            FreePageRun(TmpB, TmpPages);
        }

        Wall = 0;
        TmpA = 0;
        TmpB = 0;
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("Not enough memory for the desktop\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    ConsoleSuspend(1);

    WinCount = 0;
    NextSeq = 0;
    CascadeStep = 0;
    MenuOpen = 0;
    MenuHover = -1;
    BarHover = -1;
    CloseHover = 0;
    DragWin = 0;
    CaptureWin = 0;
    MoveWin = 0;
    QuitFlag = 0;
    IconSel = -1;
    IconLast = -1;
    BarMsg[0] = 0;
    ClockText[0] = 0;
    DirtyOn = 0;

    BuildWallpaper();
    UpdateClock();
    Active = 1;
    Invalidate(0, 0, SW, SH);

    while (KeyboardGetKey() != 0) {
    }

    if (OpenPath && OpenPath[0]) {
        EditorSpawn(OpenPath, BaseName(OpenPath));
    }

    uint64_t NextClock = TickCount + 1000;

    for (;;) {
        int Busy = 0;
        int Moved = 0;
        int Key = KeyboardGetKey();

        while (Key != 0) {
            Busy = 1;

            if (RouteKey(Key)) {
                QuitFlag = 1;
                break;
            }

            Key = KeyboardGetKey();
        }

        uint8_t Pressed = 0;
        uint8_t Held = 0;

        if (UiPollMouseEx(&Pressed, &Held)) {
            Busy = 1;
            Moved = 1;
            HandleMouse(Pressed, Held);
        }

        if (TickCount >= NextClock) {
            NextClock = TickCount + 1000;
            UpdateClock();
        }

        if (BarMsg[0] && TickCount >= BarMsgUntil) {
            MutexLock(&WmMutex);
            BarMsg[0] = 0;
            InvalidateBar();
            MutexUnlock(&WmMutex);
        }

        CollectSurfaceDirt();
        Present(Moved);

        if (QuitFlag) {
            break;
        }

        TaskSleep(Busy ? 1 : 6);
    }

    Active = 0;

    UiCursorOff();
    GfxBegin();
    GfxEnd();

    FreePageRun(Wall, WallPages);
    FreePageRun(TmpA, TmpPages);
    FreePageRun(TmpB, TmpPages);
    Wall = 0;
    TmpA = 0;
    TmpB = 0;

    ConsoleSuspend(0);
}
