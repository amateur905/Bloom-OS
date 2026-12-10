#pragma once

#include <stdint.h>
#include "fs_types.h"

typedef struct {
    int Device;
    uint64_t StartLba;
    uint32_t SectorsPerCluster;
    uint32_t FatStart;
    uint32_t HeapStart;
    uint32_t ClusterCount;
    uint32_t RootCluster;
    uint8_t *SectorBuffer;
    uint8_t *FatBuffer;
    uint64_t FatBufferLba;
    int FatBufferValid;
    uint32_t CursorFirst;
    uint32_t CursorIndex;
    uint32_t CursorCluster;
    uint8_t *BitmapBuffer;
    uint32_t BitmapCluster;
    uint32_t BitmapBytes;
    uint32_t BitmapPage;
    int BitmapValid;
    int BitmapDirty;
    uint32_t NextFree;
    int CanWrite;
    int FatDirty;
    int WriteDepth;
    int WasClean;
    int IoFail;
    int NoSpace;
} EXFAT_VOLUME;

int ExfatBootSectorValid(const uint8_t *Sector);
int ExfatMount(EXFAT_VOLUME *Volume, int Device, uint64_t StartLba);
void ExfatRoot(const EXFAT_VOLUME *Volume, FAT_ENTRY *Out);
int ExfatListDir(EXFAT_VOLUME *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context);
int ExfatLookup(EXFAT_VOLUME *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out);
uint32_t ExfatReadAt(EXFAT_VOLUME *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length);

int ExfatCanWrite(const EXFAT_VOLUME *Volume);
int ExfatCreate(EXFAT_VOLUME *Volume, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out);
int ExfatRemove(EXFAT_VOLUME *Volume, const FAT_ENTRY *Entry);
int ExfatRename(EXFAT_VOLUME *Volume, const FAT_ENTRY *Entry, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out);
uint32_t ExfatWriteAt(EXFAT_VOLUME *Volume, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length);
int ExfatTruncate(EXFAT_VOLUME *Volume, FAT_ENTRY *File, uint32_t NewSize);
int ExfatTouch(EXFAT_VOLUME *Volume, const FAT_ENTRY *Entry);
int ExfatDirIsEmpty(EXFAT_VOLUME *Volume, const FAT_ENTRY *Dir);
int ExfatSync(EXFAT_VOLUME *Volume);
int ExfatLastError(const EXFAT_VOLUME *Volume);
