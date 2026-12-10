#pragma once

#include <stdint.h>
#include "kenv.h"

static inline int
BlockReadFrom(int Index, uint64_t Lba, uint32_t Count, void *Buffer)
{
    return K->BlockRead(Index, Lba, Count, Buffer);
}

static inline int
BlockWriteTo(int Index, uint64_t Lba, uint32_t Count, const void *Buffer)
{
    return K->BlockWrite(Index, Lba, Count, Buffer);
}

static inline int
BlockSync(int Index)
{
    return K->BlockSync(Index);
}
