#include <stdint.h>
#include "font8x16.h"
#include "program.h"
#include "wm.h"
#include "gfx.h"
#include "ui.h"
#include "modload.h"
#include "sched.h"
#include "heap.h"
#include "idt.h"

#define TERM_PAD   8
#define TERM_COLS  80
#define TERM_ROWS  25
#define TERM_BG    0x0014161C
#define TERM_FG    0x00E6E8EE
#define TERM_DIM   0x008B93A5
#define TERM_ACC   0x007FB2FF
#define TERM_ERR   0x00FF7B72

typedef struct {
    WINDOW *Win;
    GFX_SURFACE *Surf;
    int Cols;
    int Rows;
    int CurX;
    int CurY;
    int Failed;
    uint32_t Color;
    char Name[32];
} TERM;

typedef struct {
    char Path[256];
    char Name[32];
    int IsDriver;
} PROG_LAUNCH;

static void
TermGlyph(TERM *T, int Col, int Row, char Ch)
{
    int X = TERM_PAD + Col * FONT_WIDTH;
    int Y = TERM_PAD + Row * FONT_HEIGHT;

    if (Ch < FONT_FIRST_CHAR || Ch > FONT_LAST_CHAR) {
        Ch = ' ';
    }

    const uint8_t *G = Font8x16[Ch - FONT_FIRST_CHAR];

    for (int row = 0; row < FONT_HEIGHT; row++) {
        uint32_t *Line = T->Surf->Pix + (uint64_t)(Y + row) * (uint64_t)T->Surf->W + (uint64_t)X;

        for (int col = 0; col < FONT_WIDTH; col++) {
            Line[col] = (G[row] & (0x80 >> col)) ? T->Color : TERM_BG;
        }
    }
}

static void
TermScroll(TERM *T)
{
    int W = T->Surf->W;
    uint32_t *Pix = T->Surf->Pix;
    int Top = TERM_PAD;
    int Rows = T->Rows * FONT_HEIGHT;

    for (int y = 0; y < Rows - FONT_HEIGHT; y++) {
        uint32_t *Dst = Pix + (uint64_t)(Top + y) * (uint64_t)W;
        uint32_t *Src = Pix + (uint64_t)(Top + y + FONT_HEIGHT) * (uint64_t)W;

        for (int x = 0; x < W; x++) {
            Dst[x] = Src[x];
        }
    }

    for (int y = Rows - FONT_HEIGHT; y < Rows; y++) {
        uint32_t *Dst = Pix + (uint64_t)(Top + y) * (uint64_t)W;

        for (int x = 0; x < W; x++) {
            Dst[x] = TERM_BG;
        }
    }
}

static void
TermNewLine(TERM *T)
{
    T->CurX = 0;
    T->CurY++;

    if (T->CurY >= T->Rows) {
        TermScroll(T);
        T->CurY = T->Rows - 1;
    }
}

static void
TermPutChar(TERM *T, char Ch)
{
    if (Ch == '\n') {
        TermNewLine(T);
        return;
    }

    if (Ch == '\r') {
        T->CurX = 0;
        return;
    }

    if (Ch == '\b') {
        if (T->CurX > 0) {
            T->CurX--;
        }

        return;
    }

    if (Ch == '\t') {
        int Next = (T->CurX + 8) & ~7;

        while (T->CurX < Next) {
            TermPutChar(T, ' ');
        }

        return;
    }

    if (T->CurX >= T->Cols) {
        TermNewLine(T);
    }

    TermGlyph(T, T->CurX, T->CurY, Ch);
    T->CurX++;
}

static int
TermEnsure(TERM *T)
{
    if (T->Win) {
        return 1;
    }

    if (T->Failed || !DesktopActive()) {
        return 0;
    }

    GFX_SURFACE *Prev = GfxGetTarget();
    WINDOW *Win = WmCreate(T->Name, TERM_COLS * FONT_WIDTH + 2 * TERM_PAD, TERM_ROWS * FONT_HEIGHT + 2 * TERM_PAD);

    GfxSetTarget(Prev);

    if (!Win) {
        T->Failed = 1;
        return 0;
    }

    T->Win = Win;
    T->Surf = WmSurface(Win);
    T->Cols = (T->Surf->W - 2 * TERM_PAD) / FONT_WIDTH;
    T->Rows = (T->Surf->H - 2 * TERM_PAD) / FONT_HEIGHT;
    T->Color = TERM_FG;

    uint64_t Count = (uint64_t)T->Surf->W * (uint64_t)T->Surf->H;

    for (uint64_t i = 0; i < Count; i++) {
        T->Surf->Pix[i] = TERM_BG;
    }

    GfxSurfaceTouch(T->Surf, 0, 0, T->Surf->W, T->Surf->H);
    return 1;
}

static void
TermWrite(TERM *T, const char *Text, uint32_t Color)
{
    if (!TermEnsure(T)) {
        return;
    }

    T->Color = Color;

    for (const char *p = Text; *p; p++) {
        TermPutChar(T, *p);
    }

    T->Color = TERM_FG;
    GfxSurfaceTouch(T->Surf, 0, 0, T->Surf->W, T->Surf->H);
}

int
ProgramPrintHook(const char *Text)
{
    TERM *T = (TERM *)TaskLocalGet(3);

    if (!T) {
        return 0;
    }

    TermWrite(T, Text, TERM_FG);
    return 1;
}

static void
StatusText(int Status, char *Out, int Max)
{
    const char *Msg;

    switch (Status) {
    case MODFILE_NOTFOUND:
        Msg = "Cannot open the file";
        break;
    case MODFILE_NOTFILE:
        Msg = "This is not a file";
        break;
    case MODFILE_READ:
        Msg = "Read error";
        break;
    case MODFILE_INVALID:
        Msg = "Not a valid Bloom module";
        break;
    case MODFILE_WRONGKIND:
        Msg = "Wrong kind of module";
        break;
    case MODFILE_MEMORY:
        Msg = "Could not load the module";
        break;
    case MODFILE_LOADED:
        Msg = "Already loaded";
        break;
    case MODFILE_STARTFAIL:
        Msg = "The driver did not start";
        break;
    default:
        Msg = "Failed";
        break;
    }

    UiStrCopy(Out, Msg, Max);

    if (ModFileError()[0]) {
        UiStrAppend(Out, ": ", Max);
        UiStrAppend(Out, ModFileError(), Max);
    }

    UiStrAppend(Out, "\n", Max);
}

static void
WaitClose(TERM *T)
{
    for (;;) {
        WM_EVENT Ev;

        if (!WmWait(T->Win, &Ev, 0)) {
            continue;
        }

        if (Ev.Type == WE_CLOSE || (Ev.Type == WE_KEY && (Ev.A == 27 || Ev.A == '\n'))) {
            return;
        }
    }
}

static int
AskLoad(TERM *T)
{
    for (;;) {
        WM_EVENT Ev;

        if (!WmWait(T->Win, &Ev, 0)) {
            continue;
        }

        if (Ev.Type == WE_CLOSE) {
            return 0;
        }

        if (Ev.Type == WE_KEY) {
            return Ev.A == 'y' || Ev.A == 'Y';
        }
    }
}

static void
ProgramTask(void *Arg)
{
    PROG_LAUNCH *L = (PROG_LAUNCH *)Arg;
    TERM *T = (TERM *)kzalloc(sizeof(TERM));

    if (!T) {
        kfree(L);
        return;
    }

    UiStrCopy(T->Name, L->Name, (int)sizeof(T->Name));
    T->Color = TERM_FG;
    TaskLocalSet(3, T);

    int Result = 0;
    int Status = MODFILE_OK;
    int Ran = 0;
    char Line[200];

    if (L->IsDriver) {
        TermWrite(T, "Driver: ", TERM_ACC);
        TermWrite(T, L->Name, TERM_ACC);
        TermWrite(T, "\n", TERM_FG);
        TermWrite(T, L->Path, TERM_DIM);
        TermWrite(T, "\n\nLoad this driver into the running system? Press Y to load, any other key to cancel.\n", TERM_FG);

        if (T->Win && AskLoad(T)) {
            Status = ModLoadDriverFile(L->Path, &Result);
            Ran = 1;

            if (Status == MODFILE_OK) {
                TermWrite(T, "Driver loaded.\n", TERM_FG);
            }
        }
    } else {
        char *Argv[2];

        Argv[0] = L->Name;
        Argv[1] = 0;
        Status = ModRunFile(L->Path, 1, Argv, &Result);
        Ran = 1;
    }

    if (T->Win) {
        WmDestroyOwned(TaskCurrentId(), T->Win);
    } else {
        WmDestroyOwned(TaskCurrentId(), 0);
    }

    if (Ran && Status != MODFILE_OK) {
        StatusText(Status, Line, (int)sizeof(Line));
        TermWrite(T, Line, TERM_ERR);
    } else if (Ran && !L->IsDriver && T->Win) {
        TermWrite(T, "\nProgram finished, exit code ", TERM_DIM);
        UiUIntToText((uint64_t)(uint32_t)Result, Line);
        TermWrite(T, Line, TERM_DIM);
        TermWrite(T, "\n", TERM_DIM);
    }

    if (T->Win) {
        char Title[48];

        UiStrCopy(Title, L->Name, (int)sizeof(Title));
        UiStrAppend(Title, " [done]", (int)sizeof(Title));
        WmSetTitle(T->Win, Title);
        TermWrite(T, "\nClose this window when done.\n", TERM_DIM);
        WaitClose(T);
        WmDestroy(T->Win);
    }

    TaskLocalSet(3, 0);
    kfree(T);
    kfree(L);
}

int
ProgramSpawn(const char *Path, const char *Name, int IsDriver)
{
    PROG_LAUNCH *L = (PROG_LAUNCH *)kzalloc(sizeof(PROG_LAUNCH));

    if (!L) {
        return -1;
    }

    UiStrCopy(L->Path, Path, (int)sizeof(L->Path));
    UiStrCopy(L->Name, Name, (int)sizeof(L->Name));
    L->IsDriver = IsDriver;

    if (WmSpawn("program", ProgramTask, L) != 0) {
        kfree(L);
        return -1;
    }

    return 0;
}

void *
ProgWinCreate(const char *Title, int Width, int Height)
{
    return WmCreate(Title, Width, Height);
}

void
ProgWinDestroy(void *Win)
{
    WmDestroy((WINDOW *)Win);
}

int
ProgWinWait(void *Win, KAPI_EVENT *Event, uint32_t TimeoutMs)
{
    WM_EVENT Ev;

    if (!Win || !WmWait((WINDOW *)Win, &Ev, TimeoutMs)) {
        return 0;
    }

    Event->Type = Ev.Type;
    Event->A = Ev.A;
    Event->B = Ev.B;
    Event->C = Ev.C;
    return 1;
}

void
ProgWinSetTitle(void *Win, const char *Title)
{
    if (Win) {
        WmSetTitle((WINDOW *)Win, Title);
    }
}

uint32_t *
ProgWinPixels(void *Win, int *Width, int *Height)
{
    if (!Win) {
        return 0;
    }

    GFX_SURFACE *S = WmSurface((WINDOW *)Win);

    *Width = S->W;
    *Height = S->H;
    return S->Pix;
}

void
ProgWinPresent(void *Win, int X, int Y, int Width, int Height)
{
    if (Win) {
        GfxSurfaceTouch(WmSurface((WINDOW *)Win), X, Y, Width, Height);
    }
}

void
ProgWinFillRect(void *Win, int X, int Y, int Width, int Height, uint32_t Color)
{
    if (!Win) {
        return;
    }

    GFX_SURFACE *Prev = GfxGetTarget();

    GfxSetTarget(WmSurface((WINDOW *)Win));
    FillRect((uint32_t)X, (uint32_t)Y, (uint32_t)Width, (uint32_t)Height, Color);
    GfxSetTarget(Prev);
}

void
ProgWinText(void *Win, int X, int Y, const char *Text, uint32_t Color)
{
    if (!Win) {
        return;
    }

    GFX_SURFACE *Prev = GfxGetTarget();

    GfxSetTarget(WmSurface((WINDOW *)Win));
    GfxBegin();

    for (int i = 0; Text[i]; i++) {
        DrawChar((uint32_t)(X + i * FONT_WIDTH), (uint32_t)Y, Text[i], Color);
    }

    GfxEnd();
    GfxSetTarget(Prev);
}

uint64_t
ProgTickMs(void)
{
    return TickCount;
}
