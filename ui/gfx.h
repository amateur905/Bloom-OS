#pragma once

#include <stdint.h>
#include "boot_info.h"

#ifndef FONT_WIDTH
#define FONT_WIDTH 8
#endif

#ifndef FONT_HEIGHT
#define FONT_HEIGHT 16
#endif

extern volatile uint32_t *FrameBuffer;
extern uint64_t ScreenWidth;
extern uint64_t ScreenHeight;
extern uint64_t Stride;

void GfxInit(BOOT_INFO *Info);
void PutPixel(uint32_t x, uint32_t y, uint32_t color);
void FillScreen(uint32_t color);
void FillRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color);
void DrawChar(uint32_t x, uint32_t y, char ch, uint32_t color);
void DrawCell(uint32_t x, uint32_t y, char ch, uint32_t fg, uint32_t bg);
void DrawString(uint32_t x, uint32_t y, const char *s, uint32_t color);
void DrawUInt64(uint32_t x, uint32_t y, uint64_t value, uint32_t color);

void GfxBackInit(void);
int GfxHasBack(void);
void GfxBegin(void);
void GfxEnd(void);
void GfxFillScreenDeferred(uint32_t color);
void GfxCopyRect(int x, int y, int w, int h);
void GfxFrontPixel(uint32_t x, uint32_t y, uint32_t color);
void GfxCursorSet(const char *const *Arrow, int W, int H, int X, int Y, int On);

typedef struct GFX_SURFACE {
    uint32_t *Pix;
    int W;
    int H;
    uint32_t Pages;
    int Batch;
    int PendX0;
    int PendY0;
    int PendX1;
    int PendY1;
    volatile int Pub;
    int PubX0;
    int PubY0;
    int PubX1;
    int PubY1;
} GFX_SURFACE;

GFX_SURFACE *GfxSurfaceCreate(int W, int H, uint32_t Fill);
void GfxSurfaceDestroy(GFX_SURFACE *S);
void GfxSetTarget(GFX_SURFACE *S);
GFX_SURFACE *GfxGetTarget(void);
int GfxSurfaceTakeDirty(GFX_SURFACE *S, int *X0, int *Y0, int *X1, int *Y1);
void GfxSurfaceMarkAll(GFX_SURFACE *S);
void GfxSurfaceTouch(GFX_SURFACE *S, int X, int Y, int W, int H);

uint32_t *GfxBackBuffer(void);
void GfxMarkDirty(int x, int y, int w, int h);
