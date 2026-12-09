#include "modload.h"
#include "kernel_api.h"
#include "klog.h"
#include "console.h"
#include "heap.h"
#include "pmm.h"
#include "sched.h"
#include "audio.h"
#include "pci.h"
#include "blockdev.h"
#include "rtc.h"
#include "fs.h"
#include "program.h"
#include "ui.h"

static MOD_STATE States[MODULE_MAX_COUNT];
static int ConsoleIsUp;
static KERNEL_API Api;

static void
ApiLog(const char *Text)
{
    KLog(Text);
}

static void
ApiPrint(const char *Text)
{
    if (ProgramPrintHook(Text)) {
        return;
    }

    if (ConsoleIsUp) {
        ConsolePrint(Text);
    } else {
        KLog(Text);
    }
}

static void
ApiPrintChar(char Ch)
{
    char Text[2] = { Ch, 0 };
    ApiPrint(Text);
}

static void
ApiPrintUInt(uint64_t Value)
{
    char Text[24];

    UiUIntToText(Value, Text);

    if (ProgramPrintHook(Text)) {
        return;
    }

    if (ConsoleIsUp) {
        ConsolePrintUInt(Value);
    } else {
        KLogUInt(Value);
    }
}

static void
ApiPrintHex(uint64_t Value, int MinDigits)
{
    char Text[24];
    int Pos = 0;
    int Digits = 16;

    while (Digits > MinDigits && Digits > 1 && ((Value >> ((Digits - 1) * 4)) & 0xF) == 0) {
        Digits--;
    }

    for (int i = Digits - 1; i >= 0; i--) {
        uint32_t D = (uint32_t)((Value >> (i * 4)) & 0xF);

        Text[Pos++] = (char)(D < 10 ? '0' + D : 'a' + D - 10);
    }

    Text[Pos] = 0;

    if (ProgramPrintHook(Text)) {
        return;
    }

    if (ConsoleIsUp) {
        ConsolePrintHex(Value, MinDigits);
    } else {
        KLogHex(Value, MinDigits);
    }
}

static void *
ApiAllocZero(uint64_t Size)
{
    return kzalloc(Size);
}

static void
ApiSleepMs(uint32_t Milliseconds)
{
    TaskSleep(Milliseconds);
}

static void
Copy(char *Dst, const char *Src, int Max)
{
    int i = 0;

    for (; i < Max - 1 && Src[i]; i++) {
        Dst[i] = Src[i];
    }
    for (; i < Max; i++) {
        Dst[i] = 0;
    }
}

static int
StrEqNoCase(const char *a, const char *b)
{
    while (*a && *b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == *b;
}

static const char *
InitErrorText(int Code)
{
    switch (Code) {
    case BLM_INIT_NO_DEVICE:
        return "no supported device found";
    case BLM_INIT_FAILED:
        return "driver failed to start";
    case BLM_INIT_API_TOO_OLD:
        return "kernel API too old for this driver";
    case BLM_INIT_BUSY:
        return "another driver already owns the device";
    default:
        return "module_init returned an error";
    }
}

static const char *
Validate(const MODULE_INFO *Src, const BLM_HEADER **Out)
{
    if (Src->Size < sizeof(BLM_HEADER)) {
        return "too small for a header";
    }

    const BLM_HEADER *H = (const BLM_HEADER *)(uintptr_t)Src->Base;

    if (H->Magic != BLM_MAGIC) {
        return "no BLM header";
    }
    if (H->FormatVersion != BLM_FORMAT_VERSION) {
        return "unsupported format version";
    }
    if (H->HeaderSize != BLM_HEADER_SIZE || H->ImageOffset != BLM_HEADER_SIZE) {
        return "bad header size";
    }
    if (H->Kind != BLM_KIND_DRIVER && H->Kind != BLM_KIND_PROGRAM) {
        return "unknown kind";
    }
    if (H->ApiVersion > BLM_API_VERSION) {
        return "needs a newer kernel API";
    }

    uint64_t Size = Src->Size;
    uint64_t ImageEnd = (uint64_t)H->ImageOffset + H->ImageSize;
    uint64_t RelocEnd = (uint64_t)H->RelocOffset + (uint64_t)H->RelocCount * 4;

    if (H->ImageSize == 0 || ImageEnd > Size) {
        return "image is outside the file";
    }
    if (H->RelocCount && (H->RelocOffset < ImageEnd || RelocEnd > Size)) {
        return "relocation table is outside the file";
    }
    if (H->MemSize < H->ImageSize || H->MemSize > 64u * 1024 * 1024) {
        return "bad memory size";
    }
    if (H->EntryOffset >= H->ImageSize) {
        return "entry point is outside the image";
    }

    BLM_HEADER Copy = *H;
    Copy.HeaderCrc = 0;

    if (Crc32Buffer(&Copy, sizeof(Copy)) != H->HeaderCrc) {
        return "header checksum mismatch";
    }
    if (Crc32Buffer((const uint8_t *)H + H->ImageOffset, H->ImageSize) != H->ImageCrc) {
        return "image checksum mismatch";
    }

    const uint32_t *Relocs = (const uint32_t *)((const uint8_t *)H + H->RelocOffset);

    for (uint32_t i = 0; i < H->RelocCount; i++) {
        if ((uint64_t)Relocs[i] + 8 > H->ImageSize) {
            return "relocation is outside the image";
        }
    }

    *Out = H;
    return 0;
}

static const char *
Load(const MODULE_INFO *Src, MOD_STATE *S)
{
    const BLM_HEADER *H;
    const char *Error = Validate(Src, &H);

    if (Error) {
        return Error;
    }

    uint32_t Pages = (H->MemSize + 4095) / 4096;
    uint8_t *Base = (uint8_t *)AllocPages(Pages);

    if (!Base) {
        return "out of memory";
    }

    for (uint64_t i = 0; i < (uint64_t)Pages * 4096; i++) {
        Base[i] = 0;
    }

    const uint8_t *Image = (const uint8_t *)H + H->ImageOffset;

    for (uint32_t i = 0; i < H->ImageSize; i++) {
        Base[i] = Image[i];
    }

    const uint32_t *Relocs = (const uint32_t *)((const uint8_t *)H + H->RelocOffset);

    for (uint32_t i = 0; i < H->RelocCount; i++) {
        uint64_t *Slot = (uint64_t *)(Base + Relocs[i]);
        *Slot += (uint64_t)(uintptr_t)Base;
    }

    S->LoadBase = (uint64_t)(uintptr_t)Base;
    S->LoadPages = Pages;
    return 0;
}

static void
Unload(MOD_STATE *S)
{
    if (S->LoadPages) {
        FreePageRun((void *)(uintptr_t)S->LoadBase, S->LoadPages);
    }
    S->LoadBase = 0;
    S->LoadPages = 0;
}

void
ModLoadInit(void)
{
    Api.Version = BLM_API_VERSION;
    Api.Size = sizeof(KERNEL_API);
    Api.Log = ApiLog;
    Api.Print = ApiPrint;
    Api.PrintChar = ApiPrintChar;
    Api.PrintUInt = ApiPrintUInt;
    Api.PrintHex = ApiPrintHex;
    Api.Alloc = kmalloc;
    Api.AllocZero = ApiAllocZero;
    Api.Free = kfree;
    Api.SleepMs = ApiSleepMs;
    Api.Crc32 = Crc32Buffer;
    Api.LogUInt = KLogUInt;
    Api.LogHex = KLogHex;
    Api.AllocPageBelow4G = AllocPageBelow4G;
    Api.AllocPages = AllocPages;
    Api.FreePage = FreePage;
    Api.PciFindByClass = PciFindByClass;
    Api.PciRead32 = PciConfigRead32;
    Api.PciWrite32 = PciConfigWrite32;
    Api.PciEnable = PciEnableDevice;
    Api.RegisterAudio = AudioRegister;
    Api.AllocPage = AllocPage;
    Api.BlockRegister = BlockRegister;
    Api.BlockRegisterEx = BlockRegisterEx;
    Api.BlockRegisterNext = BlockRegisterNext;
    Api.BlockRemove = BlockRemove;
    Api.BlockSetWriter = BlockSetWriter;
    Api.BlockRead = BlockReadFrom;
    Api.BlockWrite = BlockWriteTo;
    Api.BlockSync = BlockSync;
    Api.RtcNow = RtcNow;
    Api.FsRegisterDriver = FsRegisterDriver;
    Api.WinCreate = ProgWinCreate;
    Api.WinDestroy = ProgWinDestroy;
    Api.WinWait = ProgWinWait;
    Api.WinSetTitle = ProgWinSetTitle;
    Api.WinPixels = ProgWinPixels;
    Api.WinPresent = ProgWinPresent;
    Api.WinFillRect = ProgWinFillRect;
    Api.WinText = ProgWinText;
    Api.TickMs = ProgTickMs;

    for (int i = 0; i < ModuleCount(); i++) {
        const MODULE_INFO *Src = ModuleAt(i);
        MOD_STATE *S = &States[i];

        S->State = MOD_STATE_DATA;
        S->Error = 0;

        if (!ModuleUsable(Src) || Src->Size < sizeof(BLM_HEADER)) {
            continue;
        }

        const BLM_HEADER *H = (const BLM_HEADER *)(uintptr_t)Src->Base;

        if (H->Magic != BLM_MAGIC) {
            continue;
        }

        const BLM_HEADER *Checked;
        const char *Error = Validate(Src, &Checked);

        if (Error) {
            S->State = MOD_STATE_INVALID;
            S->Error = Error;
            S->Kind = H->Kind;
            Copy(S->Name, Src->Name, sizeof(S->Name));
            KLog("Modload: ");
            KLog(Src->Name);
            KLog(": ");
            KLog(Error);
            KLog("\n");
            continue;
        }

        S->State = MOD_STATE_READY;
        S->Kind = Checked->Kind;
        Copy(S->Name, Checked->Name, sizeof(S->Name));
        Copy(S->Info, Checked->Info, sizeof(S->Info));
    }
}

void
ModLoadConsoleUp(void)
{
    ConsoleIsUp = 1;
}

void
ModLoadDrivers(void)
{
    for (int i = 0; i < ModuleCount(); i++) {
        MOD_STATE *S = &States[i];

        if (S->State != MOD_STATE_READY || S->Kind != BLM_KIND_DRIVER) {
            continue;
        }

        const MODULE_INFO *Src = ModuleAt(i);
        const char *Error = Load(Src, S);

        if (Error) {
            S->State = MOD_STATE_FAILED;
            S->Error = Error;
            KLog("Modload: ");
            KLog(S->Name);
            KLog(": ");
            KLog(Error);
            KLog("\n");
            continue;
        }

        const BLM_HEADER *H = (const BLM_HEADER *)(uintptr_t)Src->Base;
        BLM_DRIVER_INIT Init = (BLM_DRIVER_INIT)(uintptr_t)(S->LoadBase + H->EntryOffset);

        S->Result = Init(&Api);

        if (S->Result == 0) {
            S->State = MOD_STATE_RUNNING;
            KLog("Modload: driver ");
            KLog(S->Name);
            KLog(" started\n");
        } else {
            S->State = MOD_STATE_FAILED;
            S->Error = InitErrorText(S->Result);
            Unload(S);
            KLog("Modload: driver ");
            KLog(S->Name);
            KLog(" refused to start, code ");
            KLogUInt((uint64_t)(uint32_t)S->Result);
            KLog("\n");
        }
    }
}

const MOD_STATE *
ModStateOf(int Index)
{
    if (Index < 0 || Index >= ModuleCount()) {
        return 0;
    }
    return &States[Index];
}

const char *
ModStateText(const MOD_STATE *S)
{
    switch (S->State) {
    case MOD_STATE_DATA:
        return "data";
    case MOD_STATE_INVALID:
        return S->Error ? S->Error : "invalid";
    case MOD_STATE_READY:
        return "ready";
    case MOD_STATE_RUNNING:
        return "running";
    case MOD_STATE_FAILED:
        return S->Error ? S->Error : "failed";
    default:
        return "?";
    }
}

int
ModRunProgram(const char *Name, int Argc, char **Argv, int *Result)
{
    for (int i = 0; i < ModuleCount(); i++) {
        MOD_STATE *S = &States[i];

        if (S->State == MOD_STATE_DATA) {
            continue;
        }

        int FileMatch = StrEqNoCase(ModuleAt(i)->Name, Name);
        int HeaderMatch = StrEqNoCase(S->Name, Name) && S->Kind == BLM_KIND_PROGRAM;

        if (!FileMatch && !HeaderMatch) {
            continue;
        }

        if (S->State == MOD_STATE_INVALID) {
            return -2;
        }
        if (S->Kind != BLM_KIND_PROGRAM || S->State != MOD_STATE_READY) {
            return -3;
        }

        const MODULE_INFO *Src = ModuleAt(i);
        const char *Error = Load(Src, S);

        if (Error) {
            S->Error = Error;
            return -4;
        }

        const BLM_HEADER *H = (const BLM_HEADER *)(uintptr_t)Src->Base;
        BLM_PROGRAM_MAIN Main = (BLM_PROGRAM_MAIN)(uintptr_t)(S->LoadBase + H->EntryOffset);

        *Result = Main(&Api, Argc, Argv);
        Unload(S);
        return 0;
    }

    return -1;
}

#define FILE_MAX_BYTES (8u * 1024 * 1024)
#define FILE_DRIVER_MAX 16

typedef struct {
    int Used;
    char Name[32];
    MOD_STATE State;
} FILE_DRIVER;

static FILE_DRIVER FileDrivers[FILE_DRIVER_MAX];
static const char *FileError = "";
static FS_NODE FileNode;

static int
FileFail(int Code, const char *Text)
{
    FileError = Text;
    return Code;
}

const char *
ModFileError(void)
{
    return FileError;
}

int
ModFileDriverCount(void)
{
    int N = 0;

    for (int i = 0; i < FILE_DRIVER_MAX; i++) {
        if (FileDrivers[i].Used) {
            N++;
        }
    }

    return N;
}

const char *
ModFileDriverName(int Index)
{
    int N = 0;

    for (int i = 0; i < FILE_DRIVER_MAX; i++) {
        if (FileDrivers[i].Used) {
            if (N == Index) {
                return FileDrivers[i].Name;
            }
            N++;
        }
    }

    return 0;
}

static int
ReadModuleFile(const char *Path, MODULE_INFO *Info, uint32_t *Pages)
{
    FileError = "";

    int Status = FsResolve(Path, &FileNode);

    if (Status != FS_OK) {
        return FileFail(MODFILE_NOTFOUND, FsErrorText(Status));
    }

    if (FileNode.IsDir) {
        return FileFail(MODFILE_NOTFILE, "this is a folder");
    }

    uint32_t Size = FileNode.Entry.Size;

    if (Size < sizeof(BLM_HEADER)) {
        return FileFail(MODFILE_INVALID, "too small for a header");
    }

    if (Size > FILE_MAX_BYTES) {
        return FileFail(MODFILE_INVALID, "file is too large for a module");
    }

    uint32_t Count = (Size + 4095) / 4096;
    uint8_t *Buffer = (uint8_t *)AllocPages(Count);

    if (!Buffer) {
        return FileFail(MODFILE_MEMORY, "out of memory");
    }

    uint32_t Done = 0;

    while (Done < Size) {
        uint32_t Chunk = Size - Done;

        if (Chunk > 65536) {
            Chunk = 65536;
        }

        uint32_t Got = FsRead(&FileNode, Done, Buffer + Done, Chunk);

        if (Got == 0) {
            FreePageRun(Buffer, Count);
            return FileFail(MODFILE_READ, "could not read the file");
        }

        Done += Got;
    }

    Copy(Info->Name, Path, MODULE_NAME_MAX);
    Info->Base = (uint64_t)(uintptr_t)Buffer;
    Info->Size = Size;
    Info->Crc32 = 0;
    Info->CrcNow = 0;
    Info->Flags = 0;
    Info->Status = 0;
    Info->Verify = 0;
    *Pages = Count;

    return MODFILE_OK;
}

static int
DriverNameTaken(const char *Name)
{
    for (int i = 0; i < ModuleCount(); i++) {
        const MOD_STATE *S = &States[i];

        if (S->Kind == BLM_KIND_DRIVER && S->State == MOD_STATE_RUNNING && StrEqNoCase(S->Name, Name)) {
            return 1;
        }
    }

    for (int i = 0; i < FILE_DRIVER_MAX; i++) {
        if (FileDrivers[i].Used && StrEqNoCase(FileDrivers[i].Name, Name)) {
            return 1;
        }
    }

    return 0;
}

int
ModRunFile(const char *Path, int Argc, char **Argv, int *Result)
{
    MODULE_INFO Info;
    uint32_t Pages;
    int Status = ReadModuleFile(Path, &Info, &Pages);

    if (Status != MODFILE_OK) {
        return Status;
    }

    uint8_t *Buffer = (uint8_t *)(uintptr_t)Info.Base;
    const BLM_HEADER *H = (const BLM_HEADER *)Buffer;
    MOD_STATE S;

    S.State = MOD_STATE_READY;
    S.Result = 0;
    S.Error = 0;
    S.LoadBase = 0;
    S.LoadPages = 0;

    const char *Error = Validate(&Info, &H);

    if (Error) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_INVALID, Error);
    }

    if (H->Kind != BLM_KIND_PROGRAM) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_WRONGKIND, H->Kind == BLM_KIND_DRIVER ? "this is a driver, not a program" : "not a program");
    }

    Error = Load(&Info, &S);

    if (Error) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_MEMORY, Error);
    }

    BLM_PROGRAM_MAIN Main = (BLM_PROGRAM_MAIN)(uintptr_t)(S.LoadBase + H->EntryOffset);

    *Result = Main(&Api, Argc, Argv);
    Unload(&S);
    FreePageRun(Buffer, Pages);

    return MODFILE_OK;
}

int
ModLoadDriverFile(const char *Path, int *Result)
{
    MODULE_INFO Info;
    uint32_t Pages;
    int Status = ReadModuleFile(Path, &Info, &Pages);

    if (Status != MODFILE_OK) {
        return Status;
    }

    uint8_t *Buffer = (uint8_t *)(uintptr_t)Info.Base;
    const BLM_HEADER *H = (const BLM_HEADER *)Buffer;
    const char *Error = Validate(&Info, &H);

    if (Error) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_INVALID, Error);
    }

    if (H->Kind != BLM_KIND_DRIVER) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_WRONGKIND, "this is a program, not a driver (use run)");
    }

    if (DriverNameTaken(H->Name)) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_LOADED, "a driver with this name is already loaded");
    }

    FILE_DRIVER *Slot = 0;

    for (int i = 0; i < FILE_DRIVER_MAX; i++) {
        if (!FileDrivers[i].Used) {
            Slot = &FileDrivers[i];
            break;
        }
    }

    if (!Slot) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_MEMORY, "too many drivers loaded from files");
    }

    Slot->State.State = MOD_STATE_READY;
    Slot->State.Result = 0;
    Slot->State.Error = 0;
    Slot->State.LoadBase = 0;
    Slot->State.LoadPages = 0;

    Error = Load(&Info, &Slot->State);

    if (Error) {
        FreePageRun(Buffer, Pages);
        return FileFail(MODFILE_MEMORY, Error);
    }

    BLM_DRIVER_INIT Init = (BLM_DRIVER_INIT)(uintptr_t)(Slot->State.LoadBase + H->EntryOffset);
    char Name[32];

    Copy(Name, H->Name, sizeof(Name));
    FreePageRun(Buffer, Pages);

    *Result = Init(&Api);

    if (*Result != 0) {
        Unload(&Slot->State);
        return FileFail(MODFILE_STARTFAIL, InitErrorText(*Result));
    }

    Slot->Used = 1;
    Copy(Slot->Name, Name, sizeof(Slot->Name));
    KLog("Modload: driver ");
    KLog(Name);
    KLog(" loaded from file\n");

    return MODFILE_OK;
}
