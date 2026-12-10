#include "kernel_api.h"
#include "fs_driver.h"
#include "ntfs.h"
#include "kenv.h"

const KERNEL_API *K;

static void *
NtfsMountVolume(int Device, uint64_t StartLba)
{
    NTFS_VOLUME *V = (NTFS_VOLUME *)K->AllocZero(sizeof(NTFS_VOLUME));

    if (!V) {
        return 0;
    }

    if (!NtfsMount(V, Device, StartLba)) {
        K->Free(V);
        return 0;
    }

    return V;
}

static void
NtfsRootEntry(void *Volume, FAT_ENTRY *Out)
{
    NtfsRoot((const NTFS_VOLUME *)Volume, Out);
}

static int
NtfsListEntries(void *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    return NtfsListDir((NTFS_VOLUME *)Volume, Dir, Callback, Context);
}

static int
NtfsLookupEntry(void *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    return NtfsLookup((NTFS_VOLUME *)Volume, Dir, Name, Out);
}

static uint32_t
NtfsReadEntry(void *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    return NtfsReadAt((NTFS_VOLUME *)Volume, File, Offset, Buffer, Length);
}

static const FS_DRIVER Driver = {
    .Abi = FS_DRIVER_ABI,
    .Type = FS_NTFS,
    .Name = "NTFS",
    .MountNote = " as NTFS read-only",
    .Mount = NtfsMountVolume,
    .Root = NtfsRootEntry,
    .List = NtfsListEntries,
    .Lookup = NtfsLookupEntry,
    .Read = NtfsReadEntry,
};

int
module_init(const KERNEL_API *Api)
{
    K = Api;

    if (Api->Size < sizeof(KERNEL_API) || Api->Version < 4) {
        return BLM_INIT_API_TOO_OLD;
    }

    if (!Api->FsRegisterDriver(&Driver)) {
        KLog("NTFS: driver registration refused\n");
        return BLM_INIT_FAILED;
    }

    return BLM_INIT_OK;
}
