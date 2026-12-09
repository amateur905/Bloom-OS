#pragma once

#include <stdint.h>
#include "gfx.h"

#define WE_NONE       0
#define WE_KEY        1
#define WE_MOUSE_DOWN 2
#define WE_MOUSE_UP   3
#define WE_CLOSE      4
#define WE_FOCUS      5
#define WE_MOUSE_MOVE 6

typedef struct {
    int Type;
    int A;
    int B;
    int C;
} WM_EVENT;

typedef struct WINDOW WINDOW;

typedef void (*WM_ENTRY)(void *Arg);

WINDOW *WmCreate(const char *Title, int ClientW, int ClientH);
void WmDestroy(WINDOW *Win);
int WmWait(WINDOW *Win, WM_EVENT *Ev, uint32_t TimeoutMs);
void WmSetTitle(WINDOW *Win, const char *Title);
void WmMaxClient(int *W, int *H);
int WmSpawn(const char *Name, WM_ENTRY Entry, void *Arg);
int WmWindowCount(void);
void WmPostMessage(const char *Text);
GFX_SURFACE *WmSurface(WINDOW *Win);
void WmDestroyOwned(int TaskId, WINDOW *Keep);

void DesktopRun(const char *OpenPath);
int DesktopActive(void);
