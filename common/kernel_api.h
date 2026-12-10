#pragma once

#include <stdint.h>
#include "blm.h"
#include "pci_info.h"
#include "audio_ops.h"
#include "block_ops.h"
#include "rtc_time.h"
#include "fs_driver.h"

#define KE_NONE       0
#define KE_KEY        1
#define KE_MOUSE_DOWN 2
#define KE_MOUSE_UP   3
#define KE_CLOSE      4
#define KE_FOCUS      5
#define KE_MOUSE_MOVE 6

typedef struct {
    int Type;
    int A;
    int B;
    int C;
} KAPI_EVENT;

typedef struct KERNEL_API {
    uint32_t Version;
    uint32_t Size;
    void     (*Log)(const char *Text);
    void     (*Print)(const char *Text);
    void     (*PrintChar)(char Ch);
    void     (*PrintUInt)(uint64_t Value);
    void     (*PrintHex)(uint64_t Value, int MinDigits);
    void    *(*Alloc)(uint64_t Size);
    void    *(*AllocZero)(uint64_t Size);
    void     (*Free)(void *Ptr);
    void     (*SleepMs)(uint32_t Milliseconds);
    uint32_t (*Crc32)(const void *Data, uint64_t Size);
    void     (*LogUInt)(uint64_t Value);
    void     (*LogHex)(uint64_t Value, int MinDigits);
    void    *(*AllocPageBelow4G)(void);
    void    *(*AllocPages)(uint32_t Count);
    void     (*FreePage)(void *Page);
    int      (*PciFindByClass)(uint8_t ClassCode, uint8_t SubClass, int ProgIf, int Skip, PCI_DEVICE_INFO *Out);
    uint32_t (*PciRead32)(uint8_t Bus, uint8_t Device, uint8_t Function, uint8_t Offset);
    void     (*PciWrite32)(uint8_t Bus, uint8_t Device, uint8_t Function, uint8_t Offset, uint32_t Value);
    uint16_t (*PciEnable)(uint8_t Bus, uint8_t Device, uint8_t Function);
    int      (*RegisterAudio)(const AUDIO_OPS *Ops);
    void    *(*AllocPage)(void);
    int      (*BlockRegister)(const char *Name, BLOCK_READ_FN ReadFn);
    int      (*BlockRegisterEx)(const char *Name, BLOCK_READ_EX_FN ReadFn, void *Context, uint32_t SectorSize, uint64_t SectorCount, uint32_t MaxCount);
    int      (*BlockRegisterNext)(const char *Prefix, BLOCK_READ_EX_FN ReadFn, void *Context, uint32_t SectorSize, uint64_t SectorCount, uint32_t MaxCount);
    int      (*BlockRemove)(int Index);
    int      (*BlockSetWriter)(int Index, BLOCK_WRITE_EX_FN WriteFn, BLOCK_SYNC_FN SyncFn);
    int      (*BlockRead)(int Index, uint64_t Lba, uint32_t Count, void *Buffer);
    int      (*BlockWrite)(int Index, uint64_t Lba, uint32_t Count, const void *Buffer);
    int      (*BlockSync)(int Index);
    void     (*RtcNow)(RTC_TIME *Out);
    int      (*FsRegisterDriver)(const FS_DRIVER *Driver);
    void    *(*WinCreate)(const char *Title, int Width, int Height);
    void     (*WinDestroy)(void *Win);
    int      (*WinWait)(void *Win, KAPI_EVENT *Event, uint32_t TimeoutMs);
    void     (*WinSetTitle)(void *Win, const char *Title);
    uint32_t *(*WinPixels)(void *Win, int *Width, int *Height);
    void     (*WinPresent)(void *Win, int X, int Y, int Width, int Height);
    void     (*WinFillRect)(void *Win, int X, int Y, int Width, int Height, uint32_t Color);
    void     (*WinText)(void *Win, int X, int Y, const char *Text, uint32_t Color);
    uint64_t (*TickMs)(void);
} KERNEL_API;

typedef int (*BLM_DRIVER_INIT)(const KERNEL_API *Api);
typedef int (*BLM_PROGRAM_MAIN)(const KERNEL_API *Api, int Argc, char **Argv);
