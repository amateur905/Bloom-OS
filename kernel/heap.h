#pragma once

#include <stdint.h>

typedef struct {
    uint64_t ArenaCount;
    uint64_t ArenaBytes;
    uint64_t UsedBytes;
    uint64_t UsedBlocks;
    uint64_t FreeBytes;
    uint64_t FreeBlocks;
    uint64_t LargestFree;
    uint64_t PeakUsedBytes;
    uint64_t Allocs;
    uint64_t Frees;
    uint64_t Failures;
    uint64_t Corruptions;
} HEAP_STATS;

void HeapInit(void);
void *kmalloc(uint64_t Size);
void *kzalloc(uint64_t Size);
void *krealloc(void *Ptr, uint64_t Size);
void kfree(void *Ptr);
void HeapGetStats(HEAP_STATS *Out);
uint64_t HeapCheck(void);
