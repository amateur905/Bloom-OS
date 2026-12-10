#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"

void *AllocPages(uint32_t Count) { return aligned_alloc(4096, (size_t)Count * 4096); }

static const char *const A[3] = { "X  ", "X.X", "XX " };
static uint32_t Fb[64 * 64];
static int Bad;

static void Expect(int c, const char *m) { if (!c) { printf("FAIL %s\n", m); Bad++; } }

static uint32_t Px(int x, int y) { return FrameBuffer[(uint64_t)y * Stride + x]; }

static void CheckCursor(int cx, int cy, uint32_t Bg, const char *tag)
{
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        uint32_t Want = Bg;
        int dx = x - cx, dy = y - cy;
        if (dx >= 0 && dx < 3 && dy >= 0 && dy < 3) {
            char c = A[dy][dx];
            if (c == 'X') Want = 0; else if (c == '.') Want = 0xFFFFFF;
        }
        if (Px(x, y) != Want) { printf("FAIL %s at %d,%d got %x want %x\n", tag, x, y, Px(x, y), Want); Bad++; return; }
    }
}

int main(void)
{
    BOOT_INFO Info; memset(&Info, 0, sizeof Info);
    Info.FrameBufferBase = (uint64_t)(uintptr_t)Fb; Info.Width = 64; Info.Height = 64; Info.PixelsPerScanLine = 64;
    GfxInit(&Info);
    for (int i = 0; i < 64 * 64; i++) Fb[i] = 0x111111;
    GfxBackInit();

    GfxBegin(); FillRect(0, 0, 64, 64, 0x222222); GfxCursorSet(A, 3, 3, 10, 10, 1); GfxEnd();
    CheckCursor(10, 10, 0x222222, "initial");

    GfxCursorSet(A, 3, 3, 11, 11, 1);
    GfxBegin(); GfxEnd();
    CheckCursor(11, 11, 0x222222, "move overlap");

    GfxBegin(); FillRect(0, 8, 64, 8, 0x333333); GfxCursorSet(A, 3, 3, 11, 11, 1); GfxEnd();
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        int dx = x - 11, dy = y - 11; uint32_t Bg = (y >= 8 && y < 16) ? 0x333333 : 0x222222; uint32_t Want = Bg;
        if (dx >= 0 && dx < 3 && dy >= 0 && dy < 3) { char c = A[dy][dx]; if (c == 'X') Want = 0; else if (c == '.') Want = 0xFFFFFF; }
        if (Px(x, y) != Want) { printf("FAIL hover repaint %d,%d\n", x, y); Bad++; goto next; }
    }
next:
    for (int f = 0; f < 20; f++) {
        GfxBegin(); FillRect(0, 8, 64, 8, 0x333333 + f); GfxCursorSet(A, 3, 3, 11 + f % 3, 11, 1); GfxEnd();
    }
    GfxCursorSet(A, 3, 3, 13, 11, 1);
    GfxBegin(); GfxEnd();
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        int dx = x - 13, dy = y - 11; uint32_t Bg = (y >= 8 && y < 16) ? 0x333333 + 19 : 0x222222; uint32_t Want = Bg;
        if (dx >= 0 && dx < 3 && dy >= 0 && dy < 3) { char c = A[dy][dx]; if (c == 'X') Want = 0; else if (c == '.') Want = 0xFFFFFF; }
        if (Px(x, y) != Want) { printf("FAIL animated %d,%d got %x want %x\n", x, y, Px(x, y), Want); Bad++; goto done; }
    }
done:
    GfxCursorSet(0, 0, 0, 0, 0, 0);
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        uint32_t Bg = (y >= 8 && y < 16) ? 0x333333 + 19 : 0x222222;
        if (Px(x, y) != Bg) { printf("FAIL off %d,%d\n", x, y); Bad++; goto fin; }
    }
fin:
    printf(Bad ? "FAILED\n" : "OK\n");
    return Bad;
}
