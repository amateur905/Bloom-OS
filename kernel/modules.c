#include "modules.h"
#include "klog.h"

static MODULE_INFO Modules[MODULE_MAX_COUNT];
static int Count;
static int TableValid;
static uint32_t ConfigStatus;
static uint64_t TotalBytes;
static uint32_t CrcTable[256];
static int CrcReady;

static void
CrcInit(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        CrcTable[i] = c;
    }
    CrcReady = 1;
}

uint32_t
Crc32Buffer(const void *Data, uint64_t Size)
{
    if (!CrcReady) {
        CrcInit();
    }

    const uint8_t *p = (const uint8_t *)Data;
    uint32_t Crc = 0xFFFFFFFFu;

    for (uint64_t i = 0; i < Size; i++) {
        Crc = CrcTable[(Crc ^ p[i]) & 0xFF] ^ (Crc >> 8);
    }

    return ~Crc;
}

static char
Lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + 32);
    }
    return c;
}

static int
NameEq(const char *a, const char *b)
{
    while (*a && *b) {
        if (Lower(*a) != Lower(*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == *b;
}

void
ModulesInit(const BOOT_INFO *Info)
{
    Count = 0;
    TableValid = 0;
    ConfigStatus = MODULE_CFG_OK;
    TotalBytes = 0;

    if (Info->ModuleTable == 0) {
        KLog("Modules: bootloader passed no module table\n");
        return;
    }

    const MODULE_TABLE *T = (const MODULE_TABLE *)(uintptr_t)Info->ModuleTable;

    if (T->Magic != MODULE_TABLE_MAGIC || T->Version != MODULE_TABLE_VERSION ||
        T->EntrySize != sizeof(MODULE_ENTRY) || T->Count > MODULE_MAX_COUNT) {
        KLog("Modules: module table rejected, magic ");
        KLogHex(T->Magic, 8);
        KLog(" version ");
        KLogUInt(T->Version);
        KLog(" count ");
        KLogUInt(T->Count);
        KLog("\n");
        return;
    }

    TableValid = 1;
    ConfigStatus = T->ConfigStatus;
    Count = (int)T->Count;

    if (ConfigStatus != MODULE_CFG_OK) {
        KLog("Modules: config: ");
        KLog(ModulesConfigText(ConfigStatus));
        KLog("\n");
    }

    for (int i = 0; i < Count; i++) {
        const MODULE_ENTRY *E = &T->Entries[i];
        MODULE_INFO *M = &Modules[i];

        for (int k = 0; k < MODULE_NAME_MAX; k++) {
            M->Name[k] = E->Name[k];
        }
        M->Name[MODULE_NAME_MAX - 1] = 0;
        M->Base = E->Base;
        M->Size = E->Size;
        M->Crc32 = E->Crc32;
        M->CrcNow = 0;
        M->Flags = E->Flags;
        M->Status = E->Status;
        M->Verify = MODULE_VERIFY_SKIPPED;

        if (M->Status == MODULE_STATUS_OK) {
            if (M->Base == 0 || (M->Base & 0xFFF) != 0 || M->Size == 0 ||
                M->Base + M->Size < M->Base) {
                M->Verify = MODULE_VERIFY_BAD_RANGE;
            } else {
                M->CrcNow = Crc32Buffer((const void *)(uintptr_t)M->Base, M->Size);
                M->Verify = (M->CrcNow == M->Crc32) ? MODULE_VERIFY_OK : MODULE_VERIFY_BAD_CRC;
                TotalBytes += M->Size;
            }
        }

        KLog("Modules: ");
        KLog(M->Name);
        KLog(" ");
        KLog(ModuleStatusText(M));
        if (M->Status == MODULE_STATUS_OK) {
            KLog(" at ");
            KLogHex(M->Base, 8);
            KLog(" size ");
            KLogUInt(M->Size);
            KLog(" crc ");
            KLogHex(M->Crc32, 8);
        }
        KLog((M->Flags & MODULE_FLAG_REQUIRED) ? " (required)\n" : " (optional)\n");
    }

    int Usable = 0;

    for (int i = 0; i < Count; i++) {
        if (ModuleUsable(&Modules[i])) {
            Usable++;
        }
    }

    KLog("Modules: ");
    KLogUInt((uint64_t)Usable);
    KLog(" of ");
    KLogUInt((uint64_t)Count);
    KLog(" usable, required problems ");
    KLogUInt((uint64_t)ModulesProblemCount());
    KLog("\n");
}

int
ModuleCount(void)
{
    return Count;
}

const MODULE_INFO *
ModuleAt(int Index)
{
    if (Index < 0 || Index >= Count) {
        return 0;
    }
    return &Modules[Index];
}

const MODULE_INFO *
ModuleFind(const char *Name)
{
    for (int i = 0; i < Count; i++) {
        if (NameEq(Modules[i].Name, Name)) {
            return &Modules[i];
        }
    }
    return 0;
}

int
ModuleUsable(const MODULE_INFO *M)
{
    return M && M->Status == MODULE_STATUS_OK && M->Verify == MODULE_VERIFY_OK;
}

int
ModulesProblemCount(void)
{
    int Problems = 0;

    for (int i = 0; i < Count; i++) {
        if ((Modules[i].Flags & MODULE_FLAG_REQUIRED) && !ModuleUsable(&Modules[i])) {
            Problems++;
        }
    }

    return Problems;
}

int
ModulesTableValid(void)
{
    return TableValid;
}

uint32_t
ModulesConfigStatus(void)
{
    return ConfigStatus;
}

uint64_t
ModulesTotalBytes(void)
{
    return TotalBytes;
}

const char *
ModuleStatusText(const MODULE_INFO *M)
{
    switch (M->Status) {
    case MODULE_STATUS_OK:
        if (M->Verify == MODULE_VERIFY_BAD_CRC) {
            return "bad checksum";
        }
        if (M->Verify == MODULE_VERIFY_BAD_RANGE) {
            return "bad address";
        }
        return "ok";
    case MODULE_STATUS_NOT_FOUND:
        return "not found";
    case MODULE_STATUS_READ_ERROR:
        return "read error";
    case MODULE_STATUS_NO_MEMORY:
        return "no memory";
    case MODULE_STATUS_EMPTY:
        return "empty file";
    case MODULE_STATUS_TOO_BIG:
        return "too big";
    case MODULE_STATUS_BAD_NAME:
        return "bad name";
    default:
        return "unknown error";
    }
}

const char *
ModulesConfigText(uint32_t Status)
{
    switch (Status) {
    case MODULE_CFG_OK:
        return "ok";
    case MODULE_CFG_NO_DIR:
        return "no BLOOM folder on the boot drive";
    case MODULE_CFG_NO_FILE:
        return "BLOOM/MODULES.CFG not found";
    case MODULE_CFG_READ_ERROR:
        return "MODULES.CFG read error";
    case MODULE_CFG_TOO_BIG:
        return "MODULES.CFG is larger than 4096 bytes";
    case MODULE_CFG_TOO_MANY:
        return "too many modules, extra lines ignored";
    case MODULE_CFG_SYNTAX:
        return "unrecognized line in MODULES.CFG ignored";
    default:
        return "unknown error";
    }
}
