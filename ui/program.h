#pragma once

#include <stdint.h>
#include "kernel_api.h"

int ProgramSpawn(const char *Path, const char *Name, int IsDriver);
int ProgramPrintHook(const char *Text);

void *ProgWinCreate(const char *Title, int Width, int Height);
void ProgWinDestroy(void *Win);
int ProgWinWait(void *Win, KAPI_EVENT *Event, uint32_t TimeoutMs);
void ProgWinSetTitle(void *Win, const char *Title);
uint32_t *ProgWinPixels(void *Win, int *Width, int *Height);
void ProgWinPresent(void *Win, int X, int Y, int Width, int Height);
void ProgWinFillRect(void *Win, int X, int Y, int Width, int Height, uint32_t Color);
void ProgWinText(void *Win, int X, int Y, const char *Text, uint32_t Color);
uint64_t ProgTickMs(void);
