#include "kernel_api.h"
#include "fs_driver.h"
#include "fat32.h"
#include "kenv.h"

const KERNEL_API *K;

static void *
Fat32Mount(int Device, uint64_t StartLba)
{
    FAT_VOLUME *V = (FAT_VOLUME *)K->AllocZero(sizeof(FAT_VOLUME));

    if (!V) {
        return 0;
    }

    if (!FatMount(V, Device, StartLba)) {
        K->Free(V);
        return 0;
    }

    return V;
}

static void
Fat32Root(void *Volume, FAT_ENTRY *Out)
{
    FAT_VOLUME *V = (FAT_VOLUME *)Volume;
    char *Raw = (char *)Out;

    for (uint32_t i = 0; i < sizeof(FAT_ENTRY); i++) {
        Raw[i] = 0;
    }

    Out->Attr = FAT_ATTR_DIRECTORY;
    Out->Cluster = V->RootCluster;
}

static int
Fat32List(void *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    return FatListDir((FAT_VOLUME *)Volume, Dir->Cluster, Callback, Context);
}

static int
Fat32Lookup(void *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    return FatLookup((FAT_VOLUME *)Volume, Dir->Cluster, Name, Out);
}

static uint32_t
Fat32Read(void *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    return FatReadAt((FAT_VOLUME *)Volume, File, Offset, Buffer, Length);
}

static int
Fat32CanWrite(void *Volume)
{
    return FatCanWrite((FAT_VOLUME *)Volume);
}

static int
Fat32Create(void *Volume, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out)
{
    return FatCreate((FAT_VOLUME *)Volume, Dir, Name, IsDir, Out);
}

static int
Fat32Remove(void *Volume, const FAT_ENTRY *Entry)
{
    return FatRemove((FAT_VOLUME *)Volume, Entry);
}

static int
Fat32Rename(void *Volume, const FAT_ENTRY *Entry, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out)
{
    return FatRename((FAT_VOLUME *)Volume, Entry, NewDir, NewName, Out);
}

static uint32_t
Fat32Write(void *Volume, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    return FatWriteAt((FAT_VOLUME *)Volume, File, Offset, Buffer, Length);
}

static int
Fat32LastError(void *Volume)
{
    return FatLastError((const FAT_VOLUME *)Volume);
}

static int
Fat32Truncate(void *Volume, FAT_ENTRY *File, uint32_t NewSize)
{
    return FatTruncate((FAT_VOLUME *)Volume, File, NewSize);
}

static int
Fat32Touch(void *Volume, const FAT_ENTRY *Entry)
{
    return FatTouch((FAT_VOLUME *)Volume, Entry);
}

static int
Fat32Sync(void *Volume)
{
    return FatSync((FAT_VOLUME *)Volume);
}

static const FS_DRIVER Driver = {
    .Abi = FS_DRIVER_ABI,
    .Type = FS_FAT32,
    .Name = "FAT32",
    .MountNote = " as FAT32, read-only until rw",
    .Mount = Fat32Mount,
    .Root = Fat32Root,
    .List = Fat32List,
    .Lookup = Fat32Lookup,
    .Read = Fat32Read,
    .CanWrite = Fat32CanWrite,
    .Create = Fat32Create,
    .Remove = Fat32Remove,
    .Rename = Fat32Rename,
    .Write = Fat32Write,
    .LastError = Fat32LastError,
    .Truncate = Fat32Truncate,
    .Touch = Fat32Touch,
    .Sync = Fat32Sync,
};

int
module_init(const KERNEL_API *Api)
{
    K = Api;

    if (Api->Size < sizeof(KERNEL_API) || Api->Version < 4) {
        return BLM_INIT_API_TOO_OLD;
    }

    if (!Api->FsRegisterDriver(&Driver)) {
        KLog("FAT32: driver registration refused\n");
        return BLM_INIT_FAILED;
    }

    return BLM_INIT_OK;
}
