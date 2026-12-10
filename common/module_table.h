#pragma once

#include <stdint.h>

#define MODULE_TABLE_MAGIC    0x4D444C42u
#define MODULE_TABLE_VERSION  1u
#define MODULE_MAX_COUNT      32
#define MODULE_NAME_MAX       32

#define MODULE_FLAG_REQUIRED  0x1u

#define MODULE_STATUS_OK          0u
#define MODULE_STATUS_NOT_FOUND   1u
#define MODULE_STATUS_READ_ERROR  2u
#define MODULE_STATUS_NO_MEMORY   3u
#define MODULE_STATUS_EMPTY       4u
#define MODULE_STATUS_TOO_BIG     5u
#define MODULE_STATUS_BAD_NAME    6u

#define MODULE_CFG_OK          0u
#define MODULE_CFG_NO_DIR      1u
#define MODULE_CFG_NO_FILE     2u
#define MODULE_CFG_READ_ERROR  3u
#define MODULE_CFG_TOO_BIG     4u
#define MODULE_CFG_TOO_MANY    5u
#define MODULE_CFG_SYNTAX      6u

typedef struct {
    char     Name[MODULE_NAME_MAX];
    uint64_t Base;
    uint64_t Size;
    uint32_t Crc32;
    uint32_t Flags;
    uint32_t Status;
    uint32_t Reserved;
} MODULE_ENTRY;

typedef struct {
    uint32_t     Magic;
    uint32_t     Version;
    uint32_t     Count;
    uint32_t     EntrySize;
    uint32_t     ConfigStatus;
    uint32_t     Reserved;
    uint64_t     TotalBytes;
    MODULE_ENTRY Entries[MODULE_MAX_COUNT];
} MODULE_TABLE;
