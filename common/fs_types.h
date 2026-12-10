#pragma once

#include <stdint.h>

#define PART_SCHEME_RAW 0
#define PART_SCHEME_MBR 1
#define PART_SCHEME_GPT 2

#define FS_UNKNOWN 0
#define FS_FAT32 1
#define FS_FAT16 2
#define FS_NTFS 3
#define FS_EXFAT 4
#define FS_BITLOCKER 5
#define FS_EXT 6

#define FAT_NAME_MAX 256

#define FAT_ATTR_READ_ONLY 0x01
#define FAT_ATTR_HIDDEN    0x02
#define FAT_ATTR_SYSTEM    0x04
#define FAT_ATTR_DIRECTORY 0x10

#define FAT_W_OK 1
#define FAT_W_IO -1
#define FAT_W_EXISTS -2
#define FAT_W_NOSPACE -3
#define FAT_W_NAME -4
#define FAT_W_NOTEMPTY -5
#define FAT_W_ISDIR -6
#define FAT_W_BAD -7

typedef struct {
    char Name[FAT_NAME_MAX];
    uint8_t Attr;
    uint32_t Size;
    uint32_t Cluster;
    uint8_t NoChain;
    uint32_t DirCluster;
    uint32_t Slot;
    uint8_t SlotCount;
    uint8_t DirNoChain;
    uint32_t DirSize;
} FAT_ENTRY;

typedef int (*FAT_DIR_CB)(const FAT_ENTRY *Entry, void *Context);
