#pragma once

#include <stdint.h>
#include "fs_types.h"


typedef struct {
    int Device;
    int Number;
    uint64_t StartLba;
    uint64_t SectorCount;
    int Scheme;
    uint8_t MbrType;
    uint8_t TypeGuid[16];
    char Name[24];
    int Fs;
} PART_INFO;

int PartScanDevice(int Device);
int PartCount(void);
const PART_INFO *PartGet(int Index);
const char *PartTypeName(const PART_INFO *Part);
const char *PartFsName(int Fs);
