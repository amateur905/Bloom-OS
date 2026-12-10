#pragma once

#include <stdint.h>
#include "fs_types.h"

#define FS_DRIVER_ABI 1u

typedef struct FS_DRIVER {
    uint32_t Abi;
    int Type;
    const char *Name;
    const char *MountNote;

    void *(*Mount)(int Device, uint64_t StartLba);
    void (*Root)(void *Volume, FAT_ENTRY *Out);
    int (*List)(void *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context);
    int (*Lookup)(void *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out);
    uint32_t (*Read)(void *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length);

    int (*CanWrite)(void *Volume);
    int (*Create)(void *Volume, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out);
    int (*Remove)(void *Volume, const FAT_ENTRY *Entry);
    int (*Rename)(void *Volume, const FAT_ENTRY *Entry, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out);
    uint32_t (*Write)(void *Volume, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length);
    int (*LastError)(void *Volume);
    int (*Truncate)(void *Volume, FAT_ENTRY *File, uint32_t NewSize);
    int (*Touch)(void *Volume, const FAT_ENTRY *Entry);
    int (*Sync)(void *Volume);
} FS_DRIVER;
