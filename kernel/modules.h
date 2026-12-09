#pragma once

#include <stdint.h>
#include "boot_info.h"
#include "module_table.h"

#define MODULE_VERIFY_SKIPPED   0u
#define MODULE_VERIFY_OK        1u
#define MODULE_VERIFY_BAD_CRC   2u
#define MODULE_VERIFY_BAD_RANGE 3u

typedef struct {
    char     Name[MODULE_NAME_MAX];
    uint64_t Base;
    uint64_t Size;
    uint32_t Crc32;
    uint32_t CrcNow;
    uint32_t Flags;
    uint32_t Status;
    uint32_t Verify;
} MODULE_INFO;

void ModulesInit(const BOOT_INFO *Info);
int ModuleCount(void);
const MODULE_INFO *ModuleAt(int Index);
const MODULE_INFO *ModuleFind(const char *Name);
int ModuleUsable(const MODULE_INFO *M);
int ModulesProblemCount(void);
int ModulesTableValid(void);
uint32_t ModulesConfigStatus(void);
uint64_t ModulesTotalBytes(void);
const char *ModuleStatusText(const MODULE_INFO *M);
const char *ModulesConfigText(uint32_t Status);
uint32_t Crc32Buffer(const void *Data, uint64_t Size);
