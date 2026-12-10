#include <stdint.h>
#include "fs.h"
#include "sched.h"
#include "part.h"
#include "blockdev.h"
#include "klog.h"
#include "pmm.h"

#define PAGE_BYTES 4096
#define MAX_VOLUME_PAGES 64
#define MAX_DRIVERS 8
#define MAX_COMPONENTS 128
#define NAME_SIZE 24

typedef struct {
    char Name[NAME_SIZE];
    int Partition;
    int Type;
    int Writable;
    const FS_DRIVER *Drv;
    void *Ctx;
} FS_VOLUME;

#define VOLUMES_PER_PAGE (PAGE_BYTES / sizeof(FS_VOLUME))

static const FS_DRIVER *Drivers[MAX_DRIVERS];
static int DriverTotal;
static FS_VOLUME *VolumePages[MAX_VOLUME_PAGES];
static int VolumeTotal;
static int PartCursor;
static int CwdVolume = -1;
static char CwdPathText[FS_PATH_MAX] = "/";
static int ProtectOn = 1;
static int LastWriteError;

static FS_VOLUME *
VolumeAt(int Index)
{
    return &VolumePages[Index / VOLUMES_PER_PAGE][Index % VOLUMES_PER_PAGE];
}

static const FS_DRIVER *
DriverFor(int Type)
{
    for (int i = 0; i < DriverTotal; i++) {
        if (Drivers[i]->Type == Type) {
            return Drivers[i];
        }
    }
    return 0;
}

static int
DrvList(FS_VOLUME *V, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    return V->Drv->List(V->Ctx, Dir, Callback, Context);
}

static int
DrvLookup(FS_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    return V->Drv->Lookup(V->Ctx, Dir, Name, Out);
}

static uint32_t
DrvRead(FS_VOLUME *V, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    return V->Drv->Read(V->Ctx, File, Offset, Buffer, Length);
}

static void
DrvRoot(FS_VOLUME *V, FAT_ENTRY *Out)
{
    V->Drv->Root(V->Ctx, Out);
}

static int
DrvWritable(FS_VOLUME *V)
{
    return V->Drv->Create && V->Drv->Remove && V->Drv->Rename && V->Drv->Write && V->Drv->Truncate && V->Drv->Touch && V->Drv->CanWrite && V->Drv->CanWrite(V->Ctx);
}

static FS_VOLUME *
VolumeNext(void)
{
    int Page = VolumeTotal / VOLUMES_PER_PAGE;

    if (Page >= MAX_VOLUME_PAGES) {
        return 0;
    }

    if (!VolumePages[Page]) {
        VolumePages[Page] = (FS_VOLUME *)AllocPage();

        if (!VolumePages[Page]) {
            return 0;
        }
    }

    return &VolumePages[Page][VolumeTotal % VOLUMES_PER_PAGE];
}

static char Components[MAX_COMPONENTS][FAT_NAME_MAX];
static int ComponentCount;

static char
LowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static void
CopyText(char *Dst, const char *Src, int Max)
{
    int i = 0;
    while (Src[i] && i < Max - 1) {
        Dst[i] = Src[i];
        i++;
    }
    Dst[i] = 0;
}

static int
FsVolumeOnlineImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return 0;
    }

    int Part = VolumeAt(Index)->Partition;

    if (Part < 0 || Part >= PartCount()) {
        return 0;
    }

    return BlockIsOnline(PartGet(Part)->Device);
}

static int
FsRecoverCwdImpl(void)
{
    if (CwdVolume < 0 || FsVolumeOnlineImpl(CwdVolume)) {
        return 0;
    }

    for (int v = 0; v < VolumeTotal; v++) {
        if (FsVolumeOnlineImpl(v)) {
            CwdVolume = v;
            CwdPathText[0] = '/';
            CwdPathText[1] = 0;
            return 1;
        }
    }

    CwdVolume = -1;
    CwdPathText[0] = '/';
    CwdPathText[1] = 0;
    return 1;
}

static int
PartitionMounted(int Part)
{
    for (int v = 0; v < VolumeTotal; v++) {
        if (VolumeAt(v)->Partition == Part) {
            return 1;
        }
    }
    return 0;
}

static int
MountPartition(int Index, const FS_DRIVER *Drv)
{
    const PART_INFO *P = PartGet(Index);
    FS_VOLUME *V = VolumeNext();

    if (!V) {
        KLog("FS: volume table full\n");
        return -1;
    }

    void *Ctx = Drv->Mount(P->Device, P->StartLba);

    if (!Ctx) {
        KLog("FS: mount failed ");
        KLog(P->Name);
        KLog("\n");
        return 0;
    }

    CopyText(V->Name, P->Name, NAME_SIZE);
    V->Partition = Index;
    V->Type = P->Fs;
    V->Writable = 0;
    V->Drv = Drv;
    V->Ctx = Ctx;
    VolumeTotal++;

    KLog("FS: mounted ");
    KLog(P->Name);
    KLog(Drv->MountNote);
    KLog("\n");

    return 1;
}

static int
IsMountableType(int Fs)
{
    return Fs == FS_FAT32 || Fs == FS_EXFAT || Fs == FS_NTFS;
}

static int
MountNewPartitions(void)
{
    int Added = 0;

    while (PartCursor < PartCount()) {
        int i = PartCursor++;
        const PART_INFO *P = PartGet(i);

        if (!IsMountableType(P->Fs)) {
            continue;
        }

        const FS_DRIVER *Drv = DriverFor(P->Fs);

        if (!Drv) {
            KLog("FS: no driver for ");
            KLog(PartFsName(P->Fs));
            KLog(" on ");
            KLog(P->Name);
            KLog("\n");
            continue;
        }

        int R = MountPartition(i, Drv);

        if (R < 0) {
            break;
        }

        Added += R;
    }

    if (CwdVolume < 0) {
        for (int v = 0; v < VolumeTotal; v++) {
            if (FsVolumeOnlineImpl(v)) {
                CwdVolume = v;
                CwdPathText[0] = '/';
                CwdPathText[1] = 0;
                break;
            }
        }
    }

    return Added;
}

static int
FsRegisterDriverImpl(const FS_DRIVER *Driver)
{
    if (!Driver || Driver->Abi != FS_DRIVER_ABI || !IsMountableType(Driver->Type)) {
        return 0;
    }

    if (!Driver->Mount || !Driver->Root || !Driver->List || !Driver->Lookup || !Driver->Read || !Driver->MountNote) {
        return 0;
    }

    if (DriverFor(Driver->Type) || DriverTotal >= MAX_DRIVERS) {
        return 0;
    }

    Drivers[DriverTotal++] = Driver;

    KLog("FS: driver ");
    KLog(Driver->Name);
    KLog(" registered\n");

    for (int i = 0; i < PartCursor && i < PartCount(); i++) {
        const PART_INFO *P = PartGet(i);

        if (P->Fs != Driver->Type || PartitionMounted(i) || !BlockIsOnline(P->Device)) {
            continue;
        }

        if (MountPartition(i, Driver) < 0) {
            break;
        }
    }

    if (CwdVolume < 0) {
        for (int v = 0; v < VolumeTotal; v++) {
            if (FsVolumeOnlineImpl(v)) {
                CwdVolume = v;
                CwdPathText[0] = '/';
                CwdPathText[1] = 0;
                break;
            }
        }
    }

    return 1;
}

static int
FsInitImpl(void)
{
    for (int d = 0; d < BlockDeviceCount(); d++) {
        PartScanDevice(d);
    }

    MountNewPartitions();

    return VolumeTotal;
}

static int
FsMountDeviceImpl(int Device)
{
    PartScanDevice(Device);

    return MountNewPartitions();
}

static int
FsVolumeCountImpl(void)
{
    return VolumeTotal;
}

static const char *
FsVolumeNameImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return "";
    }
    return VolumeAt(Index)->Name;
}

static int
FsVolumePartitionImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return -1;
    }
    return VolumeAt(Index)->Partition;
}

static int
FindVolume(const char *Name, int Length)
{
    for (int v = 0; v < VolumeTotal; v++) {
        int i = 0;
        while (i < Length && VolumeAt(v)->Name[i] && LowerAscii(VolumeAt(v)->Name[i]) == LowerAscii(Name[i])) {
            i++;
        }
        if (i == Length && VolumeAt(v)->Name[i] == 0) {
            return v;
        }
    }
    return -1;
}

static int
PartitionExists(const char *Name, int Length)
{
    for (int p = 0; p < PartCount(); p++) {
        const PART_INFO *P = PartGet(p);
        int i = 0;
        while (i < Length && P->Name[i] && LowerAscii(P->Name[i]) == LowerAscii(Name[i])) {
            i++;
        }
        if (i == Length && P->Name[i] == 0) {
            return 1;
        }
    }
    return 0;
}

static void
PushComponent(const char *Text, int Length)
{
    if (ComponentCount >= MAX_COMPONENTS) {
        return;
    }

    if (Length > FAT_NAME_MAX - 1) {
        Length = FAT_NAME_MAX - 1;
    }

    for (int i = 0; i < Length; i++) {
        Components[ComponentCount][i] = Text[i];
    }
    Components[ComponentCount][Length] = 0;
    ComponentCount++;
}

static void
SplitInto(const char *Path)
{
    const char *P = Path;

    while (*P) {
        while (*P == '/' || *P == '\\') {
            P++;
        }

        const char *Start = P;
        while (*P && *P != '/' && *P != '\\') {
            P++;
        }

        int Length = (int)(P - Start);

        if (Length == 0) {
            continue;
        }

        if (Length == 1 && Start[0] == '.') {
            continue;
        }

        if (Length == 2 && Start[0] == '.' && Start[1] == '.') {
            if (ComponentCount > 0) {
                ComponentCount--;
            }
            continue;
        }

        PushComponent(Start, Length);
    }
}

static int
ParseInput(const char *Input, int *VolumeOut)
{
    const char *Colon = 0;

    for (const char *P = Input; *P && *P != '/' && *P != '\\'; P++) {
        if (*P == ':') {
            Colon = P;
            break;
        }
    }

    ComponentCount = 0;

    if (Colon) {
        int Length = (int)(Colon - Input);
        int V = FindVolume(Input, Length);

        if (V < 0) {
            return PartitionExists(Input, Length) ? FS_ERR_UNSUPPORTED : FS_ERR_NOVOLUME;
        }

        *VolumeOut = V;
        SplitInto(Colon + 1);
        return FS_OK;
    }

    if (Input[0] == '/' || Input[0] == '\\') {
        if (CwdVolume < 0) {
            return FS_ERR_NOVOLUME;
        }
        *VolumeOut = CwdVolume;
        SplitInto(Input);
        return FS_OK;
    }

    if (CwdVolume < 0) {
        return FS_ERR_NOVOLUME;
    }

    *VolumeOut = CwdVolume;
    SplitInto(CwdPathText);
    SplitInto(Input);
    return FS_OK;
}

static int
WalkComponents(int V, int Count, FS_NODE *Node)
{
    FS_VOLUME *Vol = VolumeAt(V);

    Node->Volume = V;
    Node->IsDir = 1;
    DrvRoot(Vol, &Node->Entry);

    int PathPos = 0;
    Node->Path[0] = 0;

    for (int i = 0; i < Count; i++) {
        if (!Node->IsDir) {
            return FS_ERR_NOTDIR;
        }

        FAT_ENTRY Found;

        if (!DrvLookup(Vol, &Node->Entry, Components[i], &Found)) {
            return FS_ERR_NOTFOUND;
        }

        Node->Entry = Found;
        Node->IsDir = (Found.Attr & FAT_ATTR_DIRECTORY) != 0;

        if (PathPos < FS_PATH_MAX - 2) {
            Node->Path[PathPos++] = '/';
            for (int k = 0; Found.Name[k] && PathPos < FS_PATH_MAX - 1; k++) {
                Node->Path[PathPos++] = Found.Name[k];
            }
        }
        Node->Path[PathPos] = 0;
    }

    if (PathPos == 0) {
        Node->Path[0] = '/';
        Node->Path[1] = 0;
    }

    return FS_OK;
}

static int
FsResolveImpl(const char *Input, FS_NODE *Node)
{
    int V = -1;
    int Status = ParseInput(Input, &V);

    if (Status != FS_OK) {
        return Status;
    }

    return WalkComponents(V, ComponentCount, Node);
}

static int
FsListImpl(const FS_NODE *Dir, FS_LIST_CB Callback, void *Context)
{
    if (!Dir->IsDir) {
        return FS_ERR_NOTDIR;
    }

    if (!DrvList(VolumeAt(Dir->Volume), &Dir->Entry, Callback, Context)) {
        return FS_ERR_IO;
    }

    return FS_OK;
}

static uint32_t
FsReadImpl(const FS_NODE *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    if (File->IsDir) {
        return 0;
    }

    return DrvRead(VolumeAt(File->Volume), &File->Entry, Offset, Buffer, Length);
}

static int
FsChdirImpl(const char *Input)
{
    static FS_NODE Node;
    int Status = FsResolve(Input, &Node);

    if (Status != FS_OK) {
        return Status;
    }

    if (!Node.IsDir) {
        return FS_ERR_NOTDIR;
    }

    CwdVolume = Node.Volume;
    CopyText(CwdPathText, Node.Path, FS_PATH_MAX);
    return FS_OK;
}

static int
FsHasCwdImpl(void)
{
    return CwdVolume >= 0;
}

static const char *
FsCwdVolumeImpl(void)
{
    return CwdVolume >= 0 ? VolumeAt(CwdVolume)->Name : "";
}

static const char *
FsCwdPathImpl(void)
{
    return CwdPathText;
}

const char *
FsErrorText(int Code)
{
    switch (Code) {
    case FS_ERR_NOVOLUME: return "no such volume or no volume selected";
    case FS_ERR_NOTFOUND: return "no such file or directory";
    case FS_ERR_NOTDIR: return "not a directory";
    case FS_ERR_IO: return "read error";
    case FS_ERR_PATH: return "bad path";
    case FS_ERR_UNSUPPORTED: return "filesystem is not supported yet";
    case FS_ERR_READONLY: return "volume is read-only, use: rw <volume>";
    case FS_ERR_EXISTS: return "already exists";
    case FS_ERR_NOSPACE: return "no space left on volume";
    case FS_ERR_NOTEMPTY: return "directory is not empty";
    case FS_ERR_PROTECTED: return "volume is protected, use: protect off";
    case FS_ERR_NAME: return "invalid file name";
    case FS_ERR_ISDIR: return "is a directory";
    case FS_ERR_NODEVWRITE: return "this device has no write driver (only USB storage can be written)";
    case FS_ERR_CROSSVOL: return "source and destination are on different volumes";
    case FS_ERR_INVALID: return "invalid operation";
    case FS_ERR_NOWRITEFS: return "writing to this filesystem is not supported yet";
    default: return "error";
    }
}

static int
MapWrite(int Code)
{
    switch (Code) {
    case FAT_W_OK: return FS_OK;
    case FAT_W_EXISTS: return FS_ERR_EXISTS;
    case FAT_W_NOSPACE: return FS_ERR_NOSPACE;
    case FAT_W_NAME: return FS_ERR_NAME;
    case FAT_W_NOTEMPTY: return FS_ERR_NOTEMPTY;
    case FAT_W_ISDIR: return FS_ERR_ISDIR;
    case FAT_W_BAD: return FS_ERR_INVALID;
    default: return FS_ERR_IO;
    }
}

static int
FsVolumeIndexImpl(const char *Name)
{
    int Length = 0;

    while (Name[Length] && Name[Length] != ':') {
        Length++;
    }

    return FindVolume(Name, Length);
}

static int
FsVolumeTypeImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return FS_UNKNOWN;
    }
    return VolumeAt(Index)->Type;
}

static int
FsVolumeDeviceImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return -1;
    }
    return PartGet(VolumeAt(Index)->Partition)->Device;
}

static int
FsVolumeWritableImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return 0;
    }
    return VolumeAt(Index)->Writable;
}

static int
LooksLikeBootVolume(FS_VOLUME *V)
{
    static FAT_ENTRY Root;
    static FAT_ENTRY Found;
    static FAT_ENTRY Efi;
    static FAT_ENTRY Boot;

    DrvRoot(V, &Root);

    if (!DrvLookup(V, &Root, "KERNEL.BIN", &Found)) {
        return 0;
    }

    if (!DrvLookup(V, &Root, "EFI", &Efi) || !(Efi.Attr & FAT_ATTR_DIRECTORY)) {
        return 0;
    }

    if (!DrvLookup(V, &Efi, "BOOT", &Boot) || !(Boot.Attr & FAT_ATTR_DIRECTORY)) {
        return 0;
    }

    return DrvLookup(V, &Boot, "BOOTX64.EFI", &Found);
}

static int
FsVolumeProtectionImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return FS_PROTECT_NONE;
    }

    FS_VOLUME *V = VolumeAt(Index);
    const char *Dev = BlockDeviceName(FsVolumeDevice(Index));

    if (!(Dev[0] == 'u' && Dev[1] == 's' && Dev[2] == 'b')) {
        return FS_PROTECT_INTERNAL;
    }

    if (LooksLikeBootVolume(V)) {
        return FS_PROTECT_BOOT;
    }

    return FS_PROTECT_NONE;
}

static void
FsSetProtectImpl(int On)
{
    ProtectOn = On != 0;
}

static int
FsProtectEnabledImpl(void)
{
    return ProtectOn;
}

static int
FsSyncImpl(int Index)
{
    int Ok = 1;

    for (int v = 0; v < VolumeTotal; v++) {
        if (Index >= 0 && v != Index) {
            continue;
        }

        FS_VOLUME *V = VolumeAt(v);

        if (V->Writable && V->Drv->Sync) {
            if (!V->Drv->Sync(V->Ctx)) {
                Ok = 0;
            }
        }
    }

    return Ok ? FS_OK : FS_ERR_IO;
}

static int
FsSetWritableImpl(int Index, int Writable)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return FS_ERR_NOVOLUME;
    }

    FS_VOLUME *V = VolumeAt(Index);

    if (!Writable) {
        int Status = FS_OK;

        if (V->Writable) {
            Status = FsSync(Index);
        }

        V->Writable = 0;
        return Status;
    }

    if (!DrvWritable(V)) {
        return FS_ERR_NOWRITEFS;
    }

    if (ProtectOn && FsVolumeProtection(Index) != FS_PROTECT_NONE) {
        return FS_ERR_PROTECTED;
    }

    if (!BlockCanWrite(PartGet(V->Partition)->Device)) {
        return FS_ERR_NODEVWRITE;
    }

    V->Writable = 1;

    return FS_OK;
}

static int
WritableVolume(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return FS_ERR_NOVOLUME;
    }

    FS_VOLUME *V = VolumeAt(Index);

    if (!V->Drv->Create) {
        return FS_ERR_NOWRITEFS;
    }

    if (!V->Writable) {
        return FS_ERR_READONLY;
    }

    return FS_OK;
}

static int
FsVolumeSupportsWriteImpl(int Index)
{
    if (Index < 0 || Index >= VolumeTotal) {
        return 0;
    }

    return DrvWritable(VolumeAt(Index));
}

static int
FsResolveParentImpl(const char *Input, FS_NODE *Parent, char *Name, int NameMax)
{
    int V = -1;
    int Status = ParseInput(Input, &V);

    if (Status != FS_OK) {
        return Status;
    }

    if (ComponentCount == 0) {
        return FS_ERR_PATH;
    }

    CopyText(Name, Components[ComponentCount - 1], NameMax);

    Status = WalkComponents(V, ComponentCount - 1, Parent);

    if (Status != FS_OK) {
        return Status;
    }

    if (!Parent->IsDir) {
        return FS_ERR_NOTDIR;
    }

    return FS_OK;
}

static void
ChildPath(const FS_NODE *Parent, const char *Name, char *Out)
{
    int Pos = 0;

    for (int i = 0; Parent->Path[i] && Pos < FS_PATH_MAX - 2; i++) {
        Out[Pos++] = Parent->Path[i];
    }

    if (Pos == 0 || Out[Pos - 1] != '/') {
        Out[Pos++] = '/';
    }

    for (int i = 0; Name[i] && Pos < FS_PATH_MAX - 1; i++) {
        Out[Pos++] = Name[i];
    }

    Out[Pos] = 0;
}

static int
FsCreateInImpl(const FS_NODE *Parent, const char *Name, int IsDir, FS_NODE *Out)
{
    int Status = WritableVolume(Parent->Volume);

    if (Status != FS_OK) {
        return Status;
    }

    FS_VOLUME *V = VolumeAt(Parent->Volume);
    FAT_ENTRY Made;

    int R = V->Drv->Create(V->Ctx, &Parent->Entry, Name, IsDir, &Made);

    FsSync(Parent->Volume);

    if (R != FAT_W_OK) {
        return MapWrite(R);
    }

    if (Out) {
        Out->Volume = Parent->Volume;
        Out->IsDir = IsDir != 0;
        Out->Entry = Made;
        ChildPath(Parent, Name, Out->Path);
    }

    return FS_OK;
}

static int
FsCreateImpl(const char *Input, int IsDir, FS_NODE *Out)
{
    static FS_NODE Parent;
    char Name[FAT_NAME_MAX];

    int Status = FsResolveParent(Input, &Parent, Name, FAT_NAME_MAX);

    if (Status != FS_OK) {
        return Status;
    }

    return FsCreateIn(&Parent, Name, IsDir, Out);
}

static int
FsRemoveImpl(const FS_NODE *Node)
{
    int Status = WritableVolume(Node->Volume);

    if (Status != FS_OK) {
        return Status;
    }

    if (Node->Entry.SlotCount == 0) {
        return FS_ERR_INVALID;
    }

    FS_VOLUME *Vol = VolumeAt(Node->Volume);
    int R = Vol->Drv->Remove(Vol->Ctx, &Node->Entry);

    FsSync(Node->Volume);

    return MapWrite(R);
}

static int
PathInside(const char *Inner, const char *Outer)
{
    int i = 0;

    while (Outer[i]) {
        if (LowerAscii(Inner[i]) != LowerAscii(Outer[i])) {
            return 0;
        }
        i++;
    }

    return Inner[i] == 0 || Inner[i] == '/';
}

static int
FsRenameImpl(const FS_NODE *Node, const FS_NODE *NewDir, const char *NewName, FS_NODE *Out)
{
    if (Node->Volume != NewDir->Volume) {
        return FS_ERR_CROSSVOL;
    }

    int Status = WritableVolume(Node->Volume);

    if (Status != FS_OK) {
        return Status;
    }

    if (Node->Entry.SlotCount == 0 || !NewDir->IsDir) {
        return FS_ERR_INVALID;
    }

    if (Node->IsDir && PathInside(NewDir->Path, Node->Path)) {
        return FS_ERR_INVALID;
    }

    FAT_ENTRY Made;
    FS_VOLUME *Vol = VolumeAt(Node->Volume);
    int R = Vol->Drv->Rename(Vol->Ctx, &Node->Entry, &NewDir->Entry, NewName, &Made);

    FsSync(Node->Volume);

    if (R != FAT_W_OK) {
        return MapWrite(R);
    }

    if (Out) {
        Out->Volume = Node->Volume;
        Out->IsDir = Node->IsDir;
        Out->Entry = Made;
        ChildPath(NewDir, NewName, Out->Path);
    }

    return FS_OK;
}

static uint32_t
FsWriteImpl(FS_NODE *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    LastWriteError = WritableVolume(File->Volume);

    if (LastWriteError != FS_OK || File->IsDir) {
        if (File->IsDir) {
            LastWriteError = FS_ERR_ISDIR;
        }
        return 0;
    }

    FS_VOLUME *Vol = VolumeAt(File->Volume);
    uint32_t Done;
    int Last;

    Done = Vol->Drv->Write(Vol->Ctx, &File->Entry, Offset, Buffer, Length);
    Last = Vol->Drv->LastError ? Vol->Drv->LastError(Vol->Ctx) : FAT_W_IO;

    LastWriteError = Done == Length ? FS_OK : MapWrite(Last == FAT_W_OK ? FAT_W_IO : Last);

    return Done;
}

static int
FsLastWriteErrorImpl(void)
{
    return LastWriteError;
}

static int
FsTruncateImpl(FS_NODE *File, uint32_t Size)
{
    int Status = WritableVolume(File->Volume);

    if (Status != FS_OK) {
        return Status;
    }

    if (File->IsDir) {
        return FS_ERR_ISDIR;
    }

    FS_VOLUME *Vol = VolumeAt(File->Volume);
    int R = Vol->Drv->Truncate(Vol->Ctx, &File->Entry, Size);

    FsSync(File->Volume);

    return MapWrite(R);
}

static int
FsTouchImpl(const FS_NODE *Node)
{
    int Status = WritableVolume(Node->Volume);

    if (Status != FS_OK) {
        return Status;
    }

    FS_VOLUME *Vol = VolumeAt(Node->Volume);
    int R = Vol->Drv->Touch(Vol->Ctx, &Node->Entry);

    FsSync(Node->Volume);

    return MapWrite(R);
}

static int
FsSameNodeImpl(const FS_NODE *A, const FS_NODE *B)
{
    return A->Volume == B->Volume && A->Entry.DirCluster == B->Entry.DirCluster && A->Entry.Slot == B->Entry.Slot && A->Entry.Cluster == B->Entry.Cluster;
}

int
FsRegisterDriver(const FS_DRIVER *Driver)
{
    StorageLock();
    int Result = FsRegisterDriverImpl(Driver);
    StorageUnlock();
    return Result;
}

int
FsDriverCount(void)
{
    return DriverTotal;
}

const FS_DRIVER *
FsDriverAt(int Index)
{
    if (Index < 0 || Index >= DriverTotal) {
        return 0;
    }
    return Drivers[Index];
}

const FS_DRIVER *
FsDriverForType(int Type)
{
    return DriverFor(Type);
}

int
FsInit(void)
{
    StorageLock();
    int Result = FsInitImpl();
    StorageUnlock();
    return Result;
}

int
FsMountDevice(int Device)
{
    StorageLock();
    int Result = FsMountDeviceImpl(Device);
    StorageUnlock();
    return Result;
}

int
FsVolumeOnline(int Index)
{
    StorageLock();
    int Result = FsVolumeOnlineImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsRecoverCwd(void)
{
    StorageLock();
    int Result = FsRecoverCwdImpl();
    StorageUnlock();
    return Result;
}

int
FsVolumeCount(void)
{
    StorageLock();
    int Result = FsVolumeCountImpl();
    StorageUnlock();
    return Result;
}

const char *
FsVolumeName(int Index)
{
    StorageLock();
    const char * Result = FsVolumeNameImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsVolumePartition(int Index)
{
    StorageLock();
    int Result = FsVolumePartitionImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsResolve(const char *Input, FS_NODE *Node)
{
    StorageLock();
    int Result = FsResolveImpl(Input, Node);
    StorageUnlock();
    return Result;
}

int
FsList(const FS_NODE *Dir, FS_LIST_CB Callback, void *Context)
{
    StorageLock();
    int Result = FsListImpl(Dir, Callback, Context);
    StorageUnlock();
    return Result;
}

uint32_t
FsRead(const FS_NODE *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    StorageLock();
    uint32_t Result = FsReadImpl(File, Offset, Buffer, Length);
    StorageUnlock();
    return Result;
}

int
FsChdir(const char *Input)
{
    StorageLock();
    int Result = FsChdirImpl(Input);
    StorageUnlock();
    return Result;
}

int
FsHasCwd(void)
{
    StorageLock();
    int Result = FsHasCwdImpl();
    StorageUnlock();
    return Result;
}

const char *
FsCwdVolume(void)
{
    StorageLock();
    const char * Result = FsCwdVolumeImpl();
    StorageUnlock();
    return Result;
}

const char *
FsCwdPath(void)
{
    StorageLock();
    const char * Result = FsCwdPathImpl();
    StorageUnlock();
    return Result;
}

int
FsVolumeIndex(const char *Name)
{
    StorageLock();
    int Result = FsVolumeIndexImpl(Name);
    StorageUnlock();
    return Result;
}

int
FsVolumeType(int Index)
{
    StorageLock();
    int Result = FsVolumeTypeImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsVolumeDevice(int Index)
{
    StorageLock();
    int Result = FsVolumeDeviceImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsVolumeWritable(int Index)
{
    StorageLock();
    int Result = FsVolumeWritableImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsVolumeSupportsWrite(int Index)
{
    StorageLock();
    int Result = FsVolumeSupportsWriteImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsVolumeProtection(int Index)
{
    StorageLock();
    int Result = FsVolumeProtectionImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsSetWritable(int Index, int Writable)
{
    StorageLock();
    int Result = FsSetWritableImpl(Index, Writable);
    StorageUnlock();
    return Result;
}

void
FsSetProtect(int On)
{
    StorageLock();
    FsSetProtectImpl(On);
    StorageUnlock();
}

int
FsProtectEnabled(void)
{
    StorageLock();
    int Result = FsProtectEnabledImpl();
    StorageUnlock();
    return Result;
}

int
FsResolveParent(const char *Input, FS_NODE *Parent, char *Name, int NameMax)
{
    StorageLock();
    int Result = FsResolveParentImpl(Input, Parent, Name, NameMax);
    StorageUnlock();
    return Result;
}

int
FsCreate(const char *Input, int IsDir, FS_NODE *Out)
{
    StorageLock();
    int Result = FsCreateImpl(Input, IsDir, Out);
    StorageUnlock();
    return Result;
}

int
FsCreateIn(const FS_NODE *Parent, const char *Name, int IsDir, FS_NODE *Out)
{
    StorageLock();
    int Result = FsCreateInImpl(Parent, Name, IsDir, Out);
    StorageUnlock();
    return Result;
}

int
FsRemove(const FS_NODE *Node)
{
    StorageLock();
    int Result = FsRemoveImpl(Node);
    StorageUnlock();
    return Result;
}

int
FsRename(const FS_NODE *Node, const FS_NODE *NewDir, const char *NewName, FS_NODE *Out)
{
    StorageLock();
    int Result = FsRenameImpl(Node, NewDir, NewName, Out);
    StorageUnlock();
    return Result;
}

uint32_t
FsWrite(FS_NODE *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    StorageLock();
    uint32_t Result = FsWriteImpl(File, Offset, Buffer, Length);
    StorageUnlock();
    return Result;
}

int
FsLastWriteError(void)
{
    StorageLock();
    int Result = FsLastWriteErrorImpl();
    StorageUnlock();
    return Result;
}

int
FsTruncate(FS_NODE *File, uint32_t Size)
{
    StorageLock();
    int Result = FsTruncateImpl(File, Size);
    StorageUnlock();
    return Result;
}

int
FsTouch(const FS_NODE *Node)
{
    StorageLock();
    int Result = FsTouchImpl(Node);
    StorageUnlock();
    return Result;
}

int
FsSync(int Index)
{
    StorageLock();
    int Result = FsSyncImpl(Index);
    StorageUnlock();
    return Result;
}

int
FsSameNode(const FS_NODE *A, const FS_NODE *B)
{
    StorageLock();
    int Result = FsSameNodeImpl(A, B);
    StorageUnlock();
    return Result;
}
