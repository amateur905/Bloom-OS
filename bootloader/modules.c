#include <efi.h>
#include <efilib.h>
#include "module_table.h"
#include "modules.h"

#define CFG_MAX_BYTES    4096
#define MODULE_MAX_BYTES (256ULL * 1024 * 1024)
#define READ_CHUNK       (1024 * 1024)

static UINT32 CrcTable[256];

static VOID
CrcInit(VOID)
{
    for (UINT32 i = 0; i < 256; i++) {
        UINT32 c = i;
        for (INT32 k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        CrcTable[i] = c;
    }
}

static UINT32
Crc32(const UINT8 *Data, UINT64 Size)
{
    UINT32 Crc = 0xFFFFFFFFu;

    for (UINT64 i = 0; i < Size; i++) {
        Crc = CrcTable[(Crc ^ Data[i]) & 0xFF] ^ (Crc >> 8);
    }

    return ~Crc;
}

static INT32
IsBlank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static char
Lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + 32);
    }
    return c;
}

static INT32
WordIs(const char *Start, UINTN Len, const char *Word)
{
    UINTN i = 0;

    for (; Word[i]; i++) {
        if (i >= Len || Lower(Start[i]) != Word[i]) {
            return 0;
        }
    }

    return i == Len;
}

static INT32
NameIsValid(const char *Name, UINTN Len)
{
    if (Len == 0 || Len >= MODULE_NAME_MAX) {
        return 0;
    }

    for (UINTN i = 0; i < Len; i++) {
        char c = Name[i];

        if (c < 33 || c > 126) {
            return 0;
        }
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            return 0;
        }
    }

    if (Len == 1 && Name[0] == '.') {
        return 0;
    }
    if (Len == 2 && Name[0] == '.' && Name[1] == '.') {
        return 0;
    }

    return 1;
}

static UINT32
LoadFile(EFI_FILE_HANDLE Dir, MODULE_ENTRY *E, UINT64 *TotalBytes)
{
    CHAR16 Path[MODULE_NAME_MAX];
    EFI_FILE_HANDLE File = NULL;
    EFI_STATUS Status;
    UINT32 Result = MODULE_STATUS_OK;

    for (INT32 i = 0; i < MODULE_NAME_MAX; i++) {
        Path[i] = (CHAR16)(UINT8)E->Name[i];
    }

    Status = uefi_call_wrapper(Dir->Open, 5, Dir, &File, Path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(Status)) {
        return MODULE_STATUS_NOT_FOUND;
    }

    EFI_FILE_INFO *Info = LibFileInfo(File);
    if (Info == NULL) {
        uefi_call_wrapper(File->Close, 1, File);
        return MODULE_STATUS_READ_ERROR;
    }

    UINT64 Size = Info->FileSize;
    FreePool(Info);

    if (Size == 0) {
        uefi_call_wrapper(File->Close, 1, File);
        return MODULE_STATUS_EMPTY;
    }

    if (Size > MODULE_MAX_BYTES) {
        uefi_call_wrapper(File->Close, 1, File);
        return MODULE_STATUS_TOO_BIG;
    }

    UINTN Pages = (UINTN)((Size + 0xFFF) / 0x1000);
    EFI_PHYSICAL_ADDRESS Addr = 0;

    Status = uefi_call_wrapper(BS->AllocatePages, 4, AllocateAnyPages, EfiLoaderData, Pages, &Addr);
    if (EFI_ERROR(Status)) {
        uefi_call_wrapper(File->Close, 1, File);
        return MODULE_STATUS_NO_MEMORY;
    }

    UINT8 *Dest = (UINT8 *)(UINTN)Addr;
    UINT64 Done = 0;

    while (Done < Size) {
        UINTN Chunk = (Size - Done > READ_CHUNK) ? READ_CHUNK : (UINTN)(Size - Done);

        Status = uefi_call_wrapper(File->Read, 3, File, &Chunk, Dest + Done);
        if (EFI_ERROR(Status) || Chunk == 0) {
            Result = MODULE_STATUS_READ_ERROR;
            break;
        }

        Done += Chunk;
    }

    uefi_call_wrapper(File->Close, 1, File);

    if (Result != MODULE_STATUS_OK) {
        uefi_call_wrapper(BS->FreePages, 2, Addr, Pages);
        return Result;
    }

    for (UINT64 i = Size; i < (UINT64)Pages * 0x1000; i++) {
        Dest[i] = 0;
    }

    E->Base = Addr;
    E->Size = Size;
    E->Crc32 = Crc32(Dest, Size);
    *TotalBytes += Size;

    return MODULE_STATUS_OK;
}

static const CHAR16 *
StatusText(UINT32 Status)
{
    switch (Status) {
    case MODULE_STATUS_OK:
        return L"ok";
    case MODULE_STATUS_NOT_FOUND:
        return L"file not found";
    case MODULE_STATUS_READ_ERROR:
        return L"read error";
    case MODULE_STATUS_NO_MEMORY:
        return L"out of memory";
    case MODULE_STATUS_EMPTY:
        return L"file is empty";
    case MODULE_STATUS_TOO_BIG:
        return L"file is too big";
    case MODULE_STATUS_BAD_NAME:
        return L"invalid file name";
    default:
        return L"unknown error";
    }
}

static VOID
NoteConfig(MODULE_TABLE *T, UINT32 Status)
{
    if (T->ConfigStatus == MODULE_CFG_OK) {
        T->ConfigStatus = Status;
    }
}

static VOID
ParseConfig(EFI_FILE_HANDLE Dir, const char *Text, UINTN Length, MODULE_TABLE *T)
{
    UINTN Pos = 0;

    while (Pos < Length) {
        UINTN LineEnd = Pos;
        while (LineEnd < Length && Text[LineEnd] != '\n') {
            LineEnd++;
        }

        UINTN p = Pos;
        Pos = LineEnd + 1;

        while (p < LineEnd && IsBlank(Text[p])) {
            p++;
        }

        if (p >= LineEnd || Text[p] == '#' || Text[p] == ';') {
            continue;
        }

        UINTN KeyStart = p;
        while (p < LineEnd && !IsBlank(Text[p])) {
            p++;
        }
        UINTN KeyLen = p - KeyStart;

        UINT32 Flags;
        if (WordIs(Text + KeyStart, KeyLen, "required")) {
            Flags = MODULE_FLAG_REQUIRED;
        } else if (WordIs(Text + KeyStart, KeyLen, "optional")) {
            Flags = 0;
        } else {
            NoteConfig(T, MODULE_CFG_SYNTAX);
            continue;
        }

        while (p < LineEnd && IsBlank(Text[p])) {
            p++;
        }

        UINTN NameStart = p;
        while (p < LineEnd && !IsBlank(Text[p])) {
            p++;
        }
        UINTN NameLen = p - NameStart;

        while (p < LineEnd && IsBlank(Text[p])) {
            p++;
        }

        if (NameLen == 0 || (p < LineEnd && Text[p] != '#' && Text[p] != ';')) {
            NoteConfig(T, MODULE_CFG_SYNTAX);
            continue;
        }

        if (T->Count >= MODULE_MAX_COUNT) {
            NoteConfig(T, MODULE_CFG_TOO_MANY);
            break;
        }

        MODULE_ENTRY *E = &T->Entries[T->Count++];
        E->Flags = Flags;

        UINTN Copy = NameLen < MODULE_NAME_MAX - 1 ? NameLen : MODULE_NAME_MAX - 1;
        for (UINTN i = 0; i < Copy; i++) {
            E->Name[i] = Text[NameStart + i];
        }

        if (!NameIsValid(Text + NameStart, NameLen)) {
            E->Status = MODULE_STATUS_BAD_NAME;
        } else {
            E->Status = LoadFile(Dir, E, &T->TotalBytes);
        }
    }
}

UINT64
LoadModules(EFI_FILE_HANDLE RootDir)
{
    EFI_PHYSICAL_ADDRESS TableAddr = 0;
    EFI_STATUS Status;

    Status = uefi_call_wrapper(BS->AllocatePages, 4, AllocateAnyPages, EfiLoaderData,
        (sizeof(MODULE_TABLE) + 0xFFF) / 0x1000, &TableAddr);
    if (EFI_ERROR(Status)) {
        Print(L"Modules: cannot allocate the module table: %r\r\n", Status);
        return 0;
    }

    MODULE_TABLE *T = (MODULE_TABLE *)(UINTN)TableAddr;
    UINT8 *Raw = (UINT8 *)T;
    for (UINTN i = 0; i < sizeof(MODULE_TABLE); i++) {
        Raw[i] = 0;
    }

    T->Magic = MODULE_TABLE_MAGIC;
    T->Version = MODULE_TABLE_VERSION;
    T->EntrySize = sizeof(MODULE_ENTRY);

    CrcInit();

    EFI_FILE_HANDLE Dir = NULL;
    EFI_FILE_HANDLE Cfg = NULL;

    Status = uefi_call_wrapper(RootDir->Open, 5, RootDir, &Dir, L"BLOOM", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(Status)) {
        T->ConfigStatus = MODULE_CFG_NO_DIR;
        Print(L"Modules: no BLOOM folder, continuing without modules\r\n");
        return (UINT64)TableAddr;
    }

    Status = uefi_call_wrapper(Dir->Open, 5, Dir, &Cfg, L"MODULES.CFG", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(Status)) {
        T->ConfigStatus = MODULE_CFG_NO_FILE;
        uefi_call_wrapper(Dir->Close, 1, Dir);
        Print(L"Modules: BLOOM\\MODULES.CFG not found, continuing without modules\r\n");
        return (UINT64)TableAddr;
    }

    static char Text[CFG_MAX_BYTES + 1];
    UINTN Got = CFG_MAX_BYTES + 1;

    Status = uefi_call_wrapper(Cfg->Read, 3, Cfg, &Got, Text);
    uefi_call_wrapper(Cfg->Close, 1, Cfg);

    if (EFI_ERROR(Status)) {
        T->ConfigStatus = MODULE_CFG_READ_ERROR;
        Print(L"Modules: cannot read MODULES.CFG: %r\r\n", Status);
    } else if (Got > CFG_MAX_BYTES) {
        T->ConfigStatus = MODULE_CFG_TOO_BIG;
        Print(L"Modules: MODULES.CFG is larger than %d bytes, ignored\r\n", CFG_MAX_BYTES);
    } else {
        ParseConfig(Dir, Text, Got, T);
    }

    uefi_call_wrapper(Dir->Close, 1, Dir);

    INT32 Problems = (T->ConfigStatus != MODULE_CFG_OK);

    for (UINT32 i = 0; i < T->Count; i++) {
        MODULE_ENTRY *E = &T->Entries[i];
        CHAR16 Name[MODULE_NAME_MAX];

        for (INT32 k = 0; k < MODULE_NAME_MAX; k++) {
            Name[k] = (CHAR16)(UINT8)E->Name[k];
        }

        if (E->Status == MODULE_STATUS_OK) {
            Print(L"Module OK: %s, %d bytes, crc %08x\r\n", Name, (INT32)E->Size, E->Crc32);
        } else {
            Print(L"Module %s: %s: %s\r\n",
                (E->Flags & MODULE_FLAG_REQUIRED) ? L"REQUIRED" : L"optional", Name, StatusText(E->Status));
            Problems = 1;
        }
    }

    Print(L"Modules: %d listed, %d KB loaded\r\n", (INT32)T->Count, (INT32)(T->TotalBytes / 1024));

    if (Problems) {
        uefi_call_wrapper(BS->Stall, 1, 2000000);
    }

    return (UINT64)TableAddr;
}
