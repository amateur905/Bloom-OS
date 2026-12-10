#pragma once

#include <stdint.h>

typedef int (*BLOCK_READ_FN)(uint64_t Lba, uint32_t Count, void *Buffer);
typedef int (*BLOCK_READ_EX_FN)(void *Context, uint64_t Lba, uint32_t Count, void *Buffer);
typedef int (*BLOCK_WRITE_EX_FN)(void *Context, uint64_t Lba, uint32_t Count, const void *Buffer);
typedef int (*BLOCK_SYNC_FN)(void *Context);
