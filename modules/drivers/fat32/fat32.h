#pragma once

#include <stdint.h>
#include "fs_types.h"

typedef struct {
    int Device;
    uint64_t StartLba;
    uint16_t SectorsPerCluster;
    uint32_t FatStart;
    uint32_t FirstData;
    uint32_t RootCluster;
    uint8_t *SectorBuffer;
    uint8_t *FatBuffer;
    uint64_t FatBufferLba;
    int FatBufferValid;
    uint32_t CursorFirst;
    uint32_t CursorIndex;
    uint32_t CursorCluster;
    uint8_t *Scratch;
    uint32_t FatSectors;
    uint32_t FatCount;
    uint32_t FatEntries;
    uint32_t TotalClusters;
    uint32_t FsInfoSector;
    uint32_t FreeCount;
    uint32_t NextFree;
    int MirrorAll;
    int CanWrite;
    int FatDirty;
    int WriteDepth;
    int WasClean;
    int IoFail;
    int NoSpace;
} FAT_VOLUME;

int FatBootSectorValid(const uint8_t *Sector);
int FatMount(FAT_VOLUME *Volume, int Device, uint64_t StartLba);
int FatListDir(FAT_VOLUME *Volume, uint32_t DirCluster, FAT_DIR_CB Callback, void *Context);
int FatLookup(FAT_VOLUME *Volume, uint32_t DirCluster, const char *Name, FAT_ENTRY *Out);
uint32_t FatReadAt(FAT_VOLUME *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length);

int FatCanWrite(const FAT_VOLUME *Volume);
int FatCreate(FAT_VOLUME *Volume, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out);
int FatRemove(FAT_VOLUME *Volume, const FAT_ENTRY *Entry);
int FatRename(FAT_VOLUME *Volume, const FAT_ENTRY *Entry, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out);
uint32_t FatWriteAt(FAT_VOLUME *Volume, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length);
int FatTruncate(FAT_VOLUME *Volume, FAT_ENTRY *File, uint32_t NewSize);
int FatTouch(FAT_VOLUME *Volume, const FAT_ENTRY *Entry);
int FatDirIsEmpty(FAT_VOLUME *Volume, const FAT_ENTRY *Dir);
int FatSync(FAT_VOLUME *Volume);
int FatLastError(const FAT_VOLUME *Volume);
