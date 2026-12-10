#include "kernel_api.h"
#include "fs_driver.h"
#include "exfat.h"
#include "kenv.h"

const KERNEL_API *K;

static void *
ExfWMount(int Device, uint64_t StartLba)
{
    EXFAT_VOLUME *V = (EXFAT_VOLUME *)K->AllocZero(sizeof(EXFAT_VOLUME));

    if (!V) {
        return 0;
    }

    if (!ExfatMount(V, Device, StartLba)) {
        K->Free(V);
        return 0;
    }

    return V;
}

static void
ExfWRoot(void *Volume, FAT_ENTRY *Out)
{
    ExfatRoot((const EXFAT_VOLUME *)Volume, Out);
}

static int
ExfWList(void *Volume, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    return ExfatListDir((EXFAT_VOLUME *)Volume, Dir, Callback, Context);
}

static int
ExfWLookup(void *Volume, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    return ExfatLookup((EXFAT_VOLUME *)Volume, Dir, Name, Out);
}

static uint32_t
ExfWRead(void *Volume, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    return ExfatReadAt((EXFAT_VOLUME *)Volume, File, Offset, Buffer, Length);
}

static int
ExfWCanWrite(void *Volume)
{
    return ExfatCanWrite((EXFAT_VOLUME *)Volume);
}

static int
ExfWCreate(void *Volume, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out)
{
    return ExfatCreate((EXFAT_VOLUME *)Volume, Dir, Name, IsDir, Out);
}

static int
ExfWRemove(void *Volume, const FAT_ENTRY *Entry)
{
    return ExfatRemove((EXFAT_VOLUME *)Volume, Entry);
}

static int
ExfWRename(void *Volume, const FAT_ENTRY *Entry, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out)
{
    return ExfatRename((EXFAT_VOLUME *)Volume, Entry, NewDir, NewName, Out);
}

static uint32_t
ExfWWrite(void *Volume, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    return ExfatWriteAt((EXFAT_VOLUME *)Volume, File, Offset, Buffer, Length);
}

static int
ExfWLastError(void *Volume)
{
    return ExfatLastError((const EXFAT_VOLUME *)Volume);
}

static int
ExfWTruncate(void *Volume, FAT_ENTRY *File, uint32_t NewSize)
{
    return ExfatTruncate((EXFAT_VOLUME *)Volume, File, NewSize);
}

static int
ExfWTouch(void *Volume, const FAT_ENTRY *Entry)
{
    return ExfatTouch((EXFAT_VOLUME *)Volume, Entry);
}

static int
ExfWSync(void *Volume)
{
    return ExfatSync((EXFAT_VOLUME *)Volume);
}

static const FS_DRIVER Driver = {
    .Abi = FS_DRIVER_ABI,
    .Type = FS_EXFAT,
    .Name = "exFAT",
    .MountNote = " as exFAT, read-only until rw",
    .Mount = ExfWMount,
    .Root = ExfWRoot,
    .List = ExfWList,
    .Lookup = ExfWLookup,
    .Read = ExfWRead,
    .CanWrite = ExfWCanWrite,
    .Create = ExfWCreate,
    .Remove = ExfWRemove,
    .Rename = ExfWRename,
    .Write = ExfWWrite,
    .LastError = ExfWLastError,
    .Truncate = ExfWTruncate,
    .Touch = ExfWTouch,
    .Sync = ExfWSync,
};

int
module_init(const KERNEL_API *Api)
{
    K = Api;

    if (Api->Size < sizeof(KERNEL_API) || Api->Version < 4) {
        return BLM_INIT_API_TOO_OLD;
    }

    if (!Api->FsRegisterDriver(&Driver)) {
        KLog("exFAT: driver registration refused\n");
        return BLM_INIT_FAILED;
    }

    return BLM_INIT_OK;
}
