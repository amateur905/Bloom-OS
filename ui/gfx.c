#include <stdint.h>
#include "font8x16.h"
#include "gfx.h"
#include "pmm.h"
#include "heap.h"
#include "sched.h"

volatile uint32_t *FrameBuffer;
uint64_t ScreenWidth;
uint64_t ScreenHeight;
uint64_t Stride;

void
GfxInit(BOOT_INFO *Info)
{
    FrameBuffer = (volatile uint32_t *)Info->FrameBufferBase;
    ScreenWidth = Info->Width;
    ScreenHeight = Info->Height;
    Stride = Info->PixelsPerScanLine;
}

static uint32_t *Back;
static int Batch;
static const char *const *CurArrow;
static int CurW;
static int CurH;
static int CurX;
static int CurY;
static int CurOn;
static uint32_t DirtyX0 = 0xFFFFFFFF;
static uint32_t DirtyY0 = 0xFFFFFFFF;
static uint32_t DirtyX1;
static uint32_t DirtyY1;

static void
Mark(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x < DirtyX0) {
        DirtyX0 = x;
    }
    if (y < DirtyY0) {
        DirtyY0 = y;
    }
    if (x + w > DirtyX1) {
        DirtyX1 = x + w;
    }
    if (y + h > DirtyY1) {
        DirtyY1 = y + h;
    }
}

static void
Raw(uint32_t x, uint32_t y, uint32_t color)
{
    uint64_t Index = (uint64_t)y * Stride + x;

    if (Back) {
        Back[Index] = color;

        if (Batch) {
            return;
        }
    }

    FrameBuffer[Index] = color;
}

void
GfxBackInit(void)
{
    if (Back) {
        return;
    }

    uint64_t Bytes = Stride * ScreenHeight * 4;
    uint32_t Pages = (uint32_t)((Bytes + 4095) / 4096);
    uint32_t *Memory = (uint32_t *)AllocPages(Pages);

    if (!Memory) {
        return;
    }

    for (uint64_t i = 0; i < Stride * ScreenHeight; i++) {
        Memory[i] = FrameBuffer[i];
    }

    Back = Memory;
}

int
GfxHasBack(void)
{
    return Back != 0;
}

static int ShownOn;
static int ShownX;
static int ShownY;
static int ShownW;
static int ShownH;

static void
CopySpan(uint32_t y, uint32_t X0, uint32_t X1)
{
    const uint32_t *Src = Back + (uint64_t)y * Stride;
    volatile uint32_t *Dst = FrameBuffer + (uint64_t)y * Stride;
    int OnCursorRow = CurOn && CurArrow && (int)y >= CurY && (int)y < CurY + CurH;

    if (!OnCursorRow) {
        uint32_t x = X0;

        while (x < X1 && (((uintptr_t)(Dst + x)) & 7u) != 0) {
            Dst[x] = Src[x];
            x++;
        }

        volatile uint64_t *Dst64 = (volatile uint64_t *)(Dst + x);

        while (x + 1 < X1) {
            uint64_t Pair;
            __builtin_memcpy(&Pair, Src + x, sizeof(Pair));
            *Dst64++ = Pair;
            x += 2;
        }

        if (x < X1) {
            Dst[x] = Src[x];
        }

        return;
    }

    for (uint32_t x = X0; x < X1; x++) {
        uint32_t Pixel = Src[x];
        int CX = (int)x - CurX;

        if (CX >= 0 && CX < CurW) {
            char Ch = CurArrow[(int)y - CurY][CX];

            if (Ch == 'X') {
                Pixel = 0x00000000;
            } else if (Ch == '.') {
                Pixel = 0x00FFFFFF;
            }
        }

        Dst[x] = Pixel;
    }
}

static void
CopyArea(int x, int y, int w, int h)
{
    int X0 = x < 0 ? 0 : x;
    int Y0 = y < 0 ? 0 : y;
    int X1 = x + w > (int)ScreenWidth ? (int)ScreenWidth : x + w;
    int Y1 = y + h > (int)ScreenHeight ? (int)ScreenHeight : y + h;

    for (int row = Y0; row < Y1; row++) {
        if (X1 > X0) {
            CopySpan((uint32_t)row, (uint32_t)X0, (uint32_t)X1);
        }
    }
}

static void
CursorPaint(void)
{
    for (int row = 0; row < CurH; row++) {
        int PY = CurY + row;

        if (PY < 0 || PY >= (int)ScreenHeight) {
            continue;
        }

        for (int col = 0; col < CurW; col++) {
            int PX = CurX + col;

            if (PX < 0 || PX >= (int)ScreenWidth) {
                continue;
            }

            char Ch = CurArrow[row][col];

            if (Ch == 'X') {
                FrameBuffer[(uint64_t)PY * Stride + PX] = 0x00000000;
            } else if (Ch == '.') {
                FrameBuffer[(uint64_t)PY * Stride + PX] = 0x00FFFFFF;
            }
        }
    }
}

void
GfxCursorSet(const char *const *Arrow, int W, int H, int X, int Y, int On)
{
    if (!On && ShownOn && Back) {
        CurOn = 0;
        CopyArea(ShownX, ShownY, ShownW, ShownH);
        ShownOn = 0;
    }

    CurArrow = Arrow;
    CurW = W;
    CurH = H;
    CurX = X;
    CurY = Y;
    CurOn = On;
}

static void SurfPublish(GFX_SURFACE *S);

void
GfxBegin(void)
{
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        S->Batch++;
        return;
    }

    Batch++;
}

void
GfxEnd(void)
{
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        if (S->Batch > 0) {
            S->Batch--;
        }

        if (S->Batch == 0) {
            SurfPublish(S);
        }

        return;
    }

    if (Batch > 0) {
        Batch--;
    }

    if (Batch != 0) {
        return;
    }

    if (!Back) {
        DirtyX0 = 0xFFFFFFFF;
        DirtyY0 = 0xFFFFFFFF;
        DirtyX1 = 0;
        DirtyY1 = 0;
        return;
    }

    int WantOn = CurOn && CurArrow;
    int Moved = ShownOn != WantOn || (WantOn && (ShownX != CurX || ShownY != CurY));

    if (WantOn) {
        CursorPaint();
    }

    if (DirtyX1 > DirtyX0 && DirtyY1 > DirtyY0) {
        uint32_t X1 = DirtyX1 > ScreenWidth ? (uint32_t)ScreenWidth : DirtyX1;
        uint32_t Y1 = DirtyY1 > ScreenHeight ? (uint32_t)ScreenHeight : DirtyY1;

        for (uint32_t y = DirtyY0; y < Y1; y++) {
            if (X1 > DirtyX0) {
                CopySpan(y, DirtyX0, X1);
            }
        }
    }

    if (ShownOn && Moved) {
        CopyArea(ShownX, ShownY, ShownW, ShownH);
    }

    ShownOn = WantOn;

    if (WantOn) {
        ShownX = CurX;
        ShownY = CurY;
        ShownW = CurW;
        ShownH = CurH;
    }

    DirtyX0 = 0xFFFFFFFF;
    DirtyY0 = 0xFFFFFFFF;
    DirtyX1 = 0;
    DirtyY1 = 0;
}

void
GfxCopyRect(int x, int y, int w, int h)
{
    if (!Back) {
        return;
    }

    for (int row = 0; row < h; row++) {
        int PY = y + row;

        if (PY < 0 || PY >= (int)ScreenHeight) {
            continue;
        }

        for (int col = 0; col < w; col++) {
            int PX = x + col;

            if (PX < 0 || PX >= (int)ScreenWidth) {
                continue;
            }

            uint64_t Index = (uint64_t)PY * Stride + PX;
            FrameBuffer[Index] = Back[Index];
        }
    }
}

void
GfxFrontPixel(uint32_t x, uint32_t y, uint32_t color)
{
    FrameBuffer[(uint64_t)y * Stride + x] = color;
}

static void
SurfDirty(GFX_SURFACE *S, int x, int y, int w, int h)
{
    if (x < 0) {
        w += x;
        x = 0;
    }

    if (y < 0) {
        h += y;
        y = 0;
    }

    if (x + w > S->W) {
        w = S->W - x;
    }

    if (y + h > S->H) {
        h = S->H - y;
    }

    if (w <= 0 || h <= 0) {
        return;
    }

    if (S->PendX1 <= S->PendX0 || S->PendY1 <= S->PendY0) {
        S->PendX0 = x;
        S->PendY0 = y;
        S->PendX1 = x + w;
        S->PendY1 = y + h;
    } else {
        if (x < S->PendX0) {
            S->PendX0 = x;
        }
        if (y < S->PendY0) {
            S->PendY0 = y;
        }
        if (x + w > S->PendX1) {
            S->PendX1 = x + w;
        }
        if (y + h > S->PendY1) {
            S->PendY1 = y + h;
        }
    }

    if (S->Batch == 0) {
        SurfPublish(S);
    }
}

static void
SurfPublish(GFX_SURFACE *S)
{
    if (S->PendX1 <= S->PendX0 || S->PendY1 <= S->PendY0) {
        return;
    }

    PreemptDisable();

    if (!S->Pub) {
        S->PubX0 = S->PendX0;
        S->PubY0 = S->PendY0;
        S->PubX1 = S->PendX1;
        S->PubY1 = S->PendY1;
    } else {
        if (S->PendX0 < S->PubX0) {
            S->PubX0 = S->PendX0;
        }
        if (S->PendY0 < S->PubY0) {
            S->PubY0 = S->PendY0;
        }
        if (S->PendX1 > S->PubX1) {
            S->PubX1 = S->PendX1;
        }
        if (S->PendY1 > S->PubY1) {
            S->PubY1 = S->PendY1;
        }
    }

    S->Pub = 1;
    PreemptEnable();

    S->PendX0 = 0;
    S->PendY0 = 0;
    S->PendX1 = 0;
    S->PendY1 = 0;
}

static inline void
SurfPut(GFX_SURFACE *S, int x, int y, uint32_t color)
{
    if (x >= 0 && y >= 0 && x < S->W && y < S->H) {
        S->Pix[(uint64_t)y * (uint64_t)S->W + (uint64_t)x] = color;
    }
}

GFX_SURFACE *
GfxSurfaceCreate(int W, int H, uint32_t Fill)
{
    if (W <= 0 || H <= 0 || W > 8192 || H > 8192) {
        return 0;
    }

    GFX_SURFACE *S = (GFX_SURFACE *)kzalloc(sizeof(GFX_SURFACE));

    if (!S) {
        return 0;
    }

    uint64_t Bytes = (uint64_t)W * (uint64_t)H * 4;
    S->Pages = (uint32_t)((Bytes + 4095) / 4096);
    S->Pix = (uint32_t *)AllocPages(S->Pages);

    if (!S->Pix) {
        kfree(S);
        return 0;
    }

    S->W = W;
    S->H = H;

    for (uint64_t i = 0; i < (uint64_t)W * (uint64_t)H; i++) {
        S->Pix[i] = Fill;
    }

    S->PendX0 = 0;
    S->PendY0 = 0;
    S->PendX1 = W;
    S->PendY1 = H;
    SurfPublish(S);
    return S;
}

void
GfxSurfaceDestroy(GFX_SURFACE *S)
{
    if (!S) {
        return;
    }

    if (S->Pix) {
        FreePageRun(S->Pix, S->Pages);
    }

    kfree(S);
}

void
GfxSetTarget(GFX_SURFACE *S)
{
    TaskLocalSet(0, S);
}

GFX_SURFACE *
GfxGetTarget(void)
{
    return (GFX_SURFACE *)TaskLocalGet(0);
}

int
GfxSurfaceTakeDirty(GFX_SURFACE *S, int *X0, int *Y0, int *X1, int *Y1)
{
    int Got = 0;

    PreemptDisable();

    if (S->Pub) {
        *X0 = S->PubX0;
        *Y0 = S->PubY0;
        *X1 = S->PubX1;
        *Y1 = S->PubY1;
        S->Pub = 0;
        Got = 1;
    }

    PreemptEnable();
    return Got;
}

void
GfxSurfaceTouch(GFX_SURFACE *S, int X, int Y, int W, int H)
{
    int Saved = S->Batch;

    S->Batch = 1;
    SurfDirty(S, X, Y, W, H);
    S->Batch = Saved;
    SurfPublish(S);
}

void
GfxSurfaceMarkAll(GFX_SURFACE *S)
{
    PreemptDisable();
    S->PubX0 = 0;
    S->PubY0 = 0;
    S->PubX1 = S->W;
    S->PubY1 = S->H;
    S->Pub = 1;
    PreemptEnable();
}

uint32_t *
GfxBackBuffer(void)
{
    return Back;
}

void
GfxMarkDirty(int x, int y, int w, int h)
{
    if (x < 0) {
        w += x;
        x = 0;
    }

    if (y < 0) {
        h += y;
        y = 0;
    }

    if (w <= 0 || h <= 0) {
        return;
    }

    Mark((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
}

void
PutPixel(uint32_t x, uint32_t y, uint32_t color)
{
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        SurfPut(S, (int)x, (int)y, color);
        SurfDirty(S, (int)x, (int)y, 1, 1);
        return;
    }

    Raw(x, y, color);

    if (Back && Batch) {
        Mark(x, y, 1, 1);
    }
}

void
FillScreen(uint32_t color)
{
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        for (uint64_t i = 0; i < (uint64_t)S->W * (uint64_t)S->H; i++) {
            S->Pix[i] = color;
        }

        SurfDirty(S, 0, 0, S->W, S->H);
        return;
    }

    for (uint64_t y = 0; y < ScreenHeight; y++) {
        for (uint64_t x = 0; x < ScreenWidth; x++) {
            Raw((uint32_t)x, (uint32_t)y, color);
        }
    }

    if (Back && Batch) {
        Mark(0, 0, (uint32_t)ScreenWidth, (uint32_t)ScreenHeight);
    }
}

void
GfxFillScreenDeferred(uint32_t color)
{
    if (TaskLocalGet(0)) {
        FillScreen(color);
        return;
    }

    if (!Back) {
        FillScreen(color);
        return;
    }

    for (uint64_t i = 0; i < Stride * ScreenHeight; i++) {
        Back[i] = color;
    }

    Mark(0, 0, (uint32_t)ScreenWidth, (uint32_t)ScreenHeight);
}

void
FillRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        int X0 = (int)x;
        int Y0 = (int)y;
        int X1 = (int)(x + w);
        int Y1 = (int)(y + h);

        if (X0 < 0) {
            X0 = 0;
        }
        if (Y0 < 0) {
            Y0 = 0;
        }
        if (X1 > S->W) {
            X1 = S->W;
        }
        if (Y1 > S->H) {
            Y1 = S->H;
        }

        for (int row = Y0; row < Y1; row++) {
            uint32_t *Line = S->Pix + (uint64_t)row * (uint64_t)S->W;

            for (int col = X0; col < X1; col++) {
                Line[col] = color;
            }
        }

        SurfDirty(S, X0, Y0, X1 - X0, Y1 - Y0);
        return;
    }

    for (uint32_t row = 0; row < h; row++) {
        for (uint32_t col = 0; col < w; col++) {
            Raw(x + col, y + row, color);
        }
    }

    if (Back && Batch) {
        Mark(x, y, w, h);
    }
}

void
DrawChar(uint32_t x, uint32_t y, char ch, uint32_t color)
{
    if (ch < FONT_FIRST_CHAR || ch > FONT_LAST_CHAR) {
        return;
    }

    const uint8_t *Glyph = Font8x16[ch - FONT_FIRST_CHAR];
    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        for (int row = 0; row < FONT_HEIGHT; row++) {
            uint8_t Bits = Glyph[row];
            for (int col = 0; col < FONT_WIDTH; col++) {
                if (Bits & (1 << (7 - col))) {
                    SurfPut(S, (int)x + col, (int)y + row, color);
                }
            }
        }

        SurfDirty(S, (int)x, (int)y, FONT_WIDTH, FONT_HEIGHT);
        return;
    }

    for (int row = 0; row < FONT_HEIGHT; row++) {
        uint8_t Bits = Glyph[row];
        for (int col = 0; col < FONT_WIDTH; col++) {
            if (Bits & (1 << (7 - col))) {
                Raw(x + col, y + row, color);
            }
        }
    }

    if (Back && Batch) {
        Mark(x, y, FONT_WIDTH, FONT_HEIGHT);
    }
}

void
DrawCell(uint32_t x, uint32_t y, char ch, uint32_t fg, uint32_t bg)
{
    const uint8_t *Glyph = 0;

    if (ch >= FONT_FIRST_CHAR && ch <= FONT_LAST_CHAR) {
        Glyph = Font8x16[ch - FONT_FIRST_CHAR];
    }

    GFX_SURFACE *S = (GFX_SURFACE *)TaskLocalGet(0);

    if (S) {
        for (int row = 0; row < FONT_HEIGHT; row++) {
            uint8_t Bits = Glyph ? Glyph[row] : 0;
            for (int col = 0; col < FONT_WIDTH; col++) {
                SurfPut(S, (int)x + col, (int)y + row, (Bits & (0x80 >> col)) ? fg : bg);
            }
        }

        SurfDirty(S, (int)x, (int)y, FONT_WIDTH, FONT_HEIGHT);
        return;
    }

    for (int row = 0; row < FONT_HEIGHT; row++) {
        uint8_t Bits = Glyph ? Glyph[row] : 0;
        for (int col = 0; col < FONT_WIDTH; col++) {
            Raw(x + col, y + row, (Bits & (0x80 >> col)) ? fg : bg);
        }
    }

    if (Back && Batch) {
        Mark(x, y, FONT_WIDTH, FONT_HEIGHT);
    }
}

void
DrawString(uint32_t x, uint32_t y, const char *s, uint32_t color)
{
    uint32_t CurX = x;
    for (int i = 0; s[i]; i++) {
        DrawChar(CurX, y, s[i], color);
        CurX += FONT_WIDTH;
    }
}

void
DrawUInt64(uint32_t x, uint32_t y, uint64_t value, uint32_t color)
{
    char Buffer[21];
    int Pos = 20;
    Buffer[Pos] = 0;

    if (value == 0) {
        Buffer[--Pos] = '0';
    } else {
        while (value > 0) {
            Buffer[--Pos] = (char)('0' + (value % 10));
            value /= 10;
        }
    }

    DrawString(x, y, &Buffer[Pos], color);
}
