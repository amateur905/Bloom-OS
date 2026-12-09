#pragma once

#include <stdint.h>
#include "gfx.h"

#define COL_BG        0x00F3F4F7
#define COL_BG_ALT    0x00ECEEF3
#define COL_PANEL     0x00E4E7EE
#define COL_HEADER    0x00DADEE7
#define COL_SELECT    0x00CFE0F4
#define COL_HOVER     0x00DCE3EF
#define COL_HOVER_EDGE 0x00C5D0E2
#define COL_TEXT      0x00262A33
#define COL_DIM       0x007A8294
#define COL_ACCENT    0x002F74C0
#define COL_ERROR     0x00C0392B
#define COL_WARN      0x00B7791F
#define COL_FOLDER    0x00E3AE3C
#define COL_FOLDER_DK 0x00C48F22
#define COL_FILE      0x008C96AA
#define COL_BUTTON    0x00D3D9E4
#define COL_TRACK     0x00D0D5DF
#define COL_MATCH     0x00F9E3A0

extern uint32_t UiW;
extern uint32_t UiH;
extern int UiMouseX;
extern int UiMouseY;

void UiInit(void);
void UiText(uint32_t X, uint32_t Y, const char *Str, uint32_t Color, int MaxChars);
void UiCursorHide(void);
void UiCursorShow(void);
void UiCursorRedraw(void);
void UiCursorPrepare(void);
void UiCursorOff(void);
extern uint8_t UiMouseButtons;
int UiPollMouse(uint8_t *Pressed);
int UiPollMouseEx(uint8_t *Pressed, uint8_t *Held);
int UiInside(int X, int Y, uint32_t RX, uint32_t RY, uint32_t RW, uint32_t RH);

int UiStrLen(const char *s);
void UiStrCopy(char *Dst, const char *Src, int Max);
void UiStrAppend(char *Dst, const char *Src, int Max);
int UiStrEqual(const char *a, const char *b);
char UiLower(char c);
int UiCompareNames(const char *a, const char *b);
void UiUIntToText(uint64_t Value, char *Out);
void UiFormatSize(uint32_t Size, char *Out);
void UiFormatTime(uint32_t Seconds, char *Out);
