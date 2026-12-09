#pragma once

#include <stdint.h>
#include "boot_info.h"

void InitPmm(BOOT_INFO *Info);
void *AllocPage(void);
void *AllocPageBelow4G(void);
void *AllocPages(uint32_t Count);
void FreePage(void *Addr);
void FreePageRun(void *Addr, uint32_t Count);
uint64_t GetFreePageCount(void);
uint64_t GetTotalPageCount(void);
