#pragma once

#include <stdint.h>

#define BLM_MAGIC            0x314D4C42u
#define BLM_FORMAT_VERSION   1u
#define BLM_API_VERSION      5u
#define BLM_HEADER_SIZE      128u

#define BLM_KIND_DRIVER      1u
#define BLM_KIND_PROGRAM     2u

#define BLM_INIT_OK          0
#define BLM_INIT_NO_DEVICE   1
#define BLM_INIT_FAILED      2
#define BLM_INIT_API_TOO_OLD 3
#define BLM_INIT_BUSY        4

typedef struct {
    uint32_t Magic;
    uint16_t FormatVersion;
    uint16_t Kind;
    uint32_t ApiVersion;
    uint32_t HeaderSize;
    uint32_t ImageOffset;
    uint32_t ImageSize;
    uint32_t MemSize;
    uint32_t EntryOffset;
    uint32_t RelocOffset;
    uint32_t RelocCount;
    uint32_t ImageCrc;
    uint32_t HeaderCrc;
    char     Name[32];
    char     Info[48];
} BLM_HEADER;

_Static_assert(sizeof(BLM_HEADER) == BLM_HEADER_SIZE, "BLM header must be 128 bytes");
