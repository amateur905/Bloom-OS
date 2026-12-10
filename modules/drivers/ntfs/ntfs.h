#pragma once

#include <stdint.h>
#include "fs_types.h"

#define NTFS_RUN_PAGES 16
#define NTFS_INDEX_DEPTH 8

typedef struct {
    uint8_t *Pages[NTFS_RUN_PAGES];
    uint32_t Count;
} NTFS_RUNS;

typedef struct {
    uint64_t Record;
    int Valid;
    int Resident;
    int Unsupported;
    uint64_t Size;
    uint64_t InitSize;
    uint8_t *ResData;
    uint32_t Hint;
} NTFS_STREAM;

typedef struct {
    int Device;
    uint64_t StartLba;
    uint32_t ClusterSectors;
    uint32_t RecordSize;
    uint32_t IndexSize;
    uint8_t *Rec;
    uint8_t *Rec2;
    uint8_t *Sector;
    uint8_t *ResFile;
    uint8_t *ResRoot;
    uint8_t *ResList;
    uint8_t *Index[NTFS_INDEX_DEPTH];
    NTFS_RUNS MftRuns;
    NTFS_RUNS FileRuns;
    NTFS_RUNS DirRuns;
    NTFS_RUNS ListRuns;
    NTFS_RUNS RootRuns;
    NTFS_STREAM Mft;
    NTFS_STREAM File;
    NTFS_STREAM Alloc;
    NTFS_STREAM Root;
    NTFS_STREAM List;
} NTFS_VOLUME;

int NtfsBootSectorValid(const uint8_t *Sector);
int NtfsMount(NTFS_VOLUME *Volume, int Device, uint64_t StartLba);
void NtfsRoot(const NTFS_VOLUME *Volume, FAT_ENTRY *Out);
int NtfsListDir(NTFS_VOLUME *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context);
int NtfsLookup(NTFS_VOLUME *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out);
uint32_t NtfsReadAt(NTFS_VOLUME *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length);
