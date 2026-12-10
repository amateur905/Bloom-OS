#pragma once

#include <stdint.h>
#include "fs_types.h"
#include "fs_driver.h"

#define FS_OK 1
#define FS_ERR_NOVOLUME -1
#define FS_ERR_NOTFOUND -2
#define FS_ERR_NOTDIR -3
#define FS_ERR_IO -4
#define FS_ERR_PATH -5
#define FS_ERR_UNSUPPORTED -6
#define FS_ERR_READONLY -7
#define FS_ERR_EXISTS -8
#define FS_ERR_NOSPACE -9
#define FS_ERR_NOTEMPTY -10
#define FS_ERR_PROTECTED -11
#define FS_ERR_NAME -12
#define FS_ERR_ISDIR -13
#define FS_ERR_NODEVWRITE -14
#define FS_ERR_CROSSVOL -15
#define FS_ERR_INVALID -16
#define FS_ERR_NOWRITEFS -17

#define FS_PROTECT_NONE 0
#define FS_PROTECT_INTERNAL 1
#define FS_PROTECT_BOOT 2

#define FS_PATH_MAX 512

typedef struct {
    int Volume;
    int IsDir;
    FAT_ENTRY Entry;
    char Path[FS_PATH_MAX];
} FS_NODE;

typedef int (*FS_LIST_CB)(const FAT_ENTRY *Entry, void *Context);

int FsInit(void);
int FsRegisterDriver(const FS_DRIVER *Driver);
int FsDriverCount(void);
const FS_DRIVER *FsDriverAt(int Index);
const FS_DRIVER *FsDriverForType(int Type);
int FsMountDevice(int Device);
int FsVolumeCount(void);
int FsVolumeOnline(int Index);
int FsRecoverCwd(void);
const char *FsVolumeName(int Index);
int FsVolumePartition(int Index);
int FsResolve(const char *Input, FS_NODE *Node);
int FsList(const FS_NODE *Dir, FS_LIST_CB Callback, void *Context);
uint32_t FsRead(const FS_NODE *File, uint32_t Offset, void *Buffer, uint32_t Length);
int FsChdir(const char *Input);
int FsHasCwd(void);
const char *FsCwdVolume(void);
const char *FsCwdPath(void);
const char *FsErrorText(int Code);

int FsVolumeIndex(const char *Name);
int FsVolumeType(int Index);
int FsVolumeDevice(int Index);
int FsVolumeWritable(int Index);
int FsVolumeSupportsWrite(int Index);
int FsVolumeProtection(int Index);
int FsSetWritable(int Index, int Writable);
void FsSetProtect(int On);
int FsProtectEnabled(void);
int FsResolveParent(const char *Input, FS_NODE *Parent, char *Name, int NameMax);
int FsCreate(const char *Input, int IsDir, FS_NODE *Out);
int FsCreateIn(const FS_NODE *Parent, const char *Name, int IsDir, FS_NODE *Out);
int FsRemove(const FS_NODE *Node);
int FsRename(const FS_NODE *Node, const FS_NODE *NewDir, const char *NewName, FS_NODE *Out);
uint32_t FsWrite(FS_NODE *File, uint32_t Offset, const void *Buffer, uint32_t Length);
int FsLastWriteError(void);
int FsTruncate(FS_NODE *File, uint32_t Size);
int FsTouch(const FS_NODE *Node);
int FsSync(int Index);
int FsSameNode(const FS_NODE *A, const FS_NODE *B);
