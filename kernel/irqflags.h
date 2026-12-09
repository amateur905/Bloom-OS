#pragma once

#include <stdint.h>

static inline uint64_t
IrqSave(void)
{
    uint64_t Flags;
    __asm__ __volatile__("pushfq; pop %0; cli" : "=r"(Flags) : : "memory");
    return Flags;
}

static inline void
IrqRestore(uint64_t Flags)
{
    __asm__ __volatile__("push %0; popfq" : : "r"(Flags) : "memory", "cc");
}
