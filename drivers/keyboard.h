#pragma once

#include <stdint.h>

#define KEY_UP     0x101
#define KEY_DOWN   0x102
#define KEY_LEFT   0x103
#define KEY_RIGHT  0x104
#define KEY_HOME   0x105
#define KEY_END    0x106
#define KEY_DELETE 0x107
#define KEY_PGUP   0x108
#define KEY_PGDN   0x109
#define KEY_F1     0x10A
#define KEY_F2     0x10B
#define KEY_F3     0x10C
#define KEY_F4     0x10D
#define KEY_F5     0x10E
#define KEY_F6     0x10F
#define KEY_F7     0x110
#define KEY_F8     0x111
#define KEY_F9     0x112
#define KEY_F10    0x113
#define KEY_F11    0x114
#define KEY_F12    0x115

#define MEDIA_NONE       0
#define MEDIA_VOLUME_UP  1
#define MEDIA_VOLUME_DOWN 2
#define MEDIA_MUTE       3
#define MEDIA_PLAY_PAUSE 4
#define MEDIA_STOP       5

void InitKeyboard(void);
char KeyboardGetChar(void);
int KeyboardGetKey(void);
int KeyboardCapsLock(void);
int KeyboardNumLock(void);
int KeyboardScrollLock(void);
int KeyboardTakeMedia(void);
int KeyboardRawGet(void);
