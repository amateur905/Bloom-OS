#include <stdint.h>
#include "shell.h"
#include "console.h"
#include "keyboard.h"
#include "player.h"
#include "explorer.h"
#include "wm.h"
#include "pmm.h"
#include "heap.h"
#include "modules.h"
#include "modload.h"
#include "hotplug.h"
#include "blockdev.h"
#include "audio.h"
#include "klog.h"
#include "power.h"
#include "fs.h"
#include "part.h"
#include "io.h"
#include "xhci.h"
#include "usbmsc.h"
#include "sched.h"
#include "idt.h"

#define LINE_MAX 256
#define HISTORY_SIZE 16
#define MAX_ARGS 16

typedef void (*COMMAND_FN)(int Argc, char **Argv);

typedef struct {
    const char *Name;
    const char *Help;
    COMMAND_FN Fn;
} COMMAND;


static char Line[LINE_MAX];
static int LineLen;
static char History[HISTORY_SIZE][LINE_MAX];
static int HistoryNext;
static int HistoryCount;
static int HistoryPos;

static int
StrEq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static void
StrCopy(char *Dst, const char *Src)
{
    while (*Src) {
        *Dst++ = *Src++;
    }
    *Dst = 0;
}

static uint32_t
PciRead(uint8_t Bus, uint8_t Dev, uint8_t Fn, uint8_t Off)
{
    OutL(0xCF8, 0x80000000u | ((uint32_t)Bus << 16) | ((uint32_t)Dev << 11) | ((uint32_t)Fn << 8) | (Off & 0xFC));
    return InL(0xCFC);
}

static const char *
PciClassName(uint8_t Base, uint8_t Sub, uint8_t Prog)
{
    switch (Base) {
    case 0x01:
        if (Sub == 0x08) return "NVMe";
        if (Sub == 0x06) return "SATA";
        if (Sub == 0x01) return "IDE";
        return "Storage";
    case 0x02:
        return "Network";
    case 0x03:
        return "Display";
    case 0x04:
        if (Sub == 0x03) return "Audio (HDA)";
        if (Sub == 0x01) return "Audio";
        return "Multimedia";
    case 0x05:
        return "Memory";
    case 0x06:
        if (Sub == 0x00) return "Host bridge";
        if (Sub == 0x01) return "ISA bridge";
        if (Sub == 0x04) return "PCI bridge";
        return "Bridge";
    case 0x07:
        return "Communication";
    case 0x08:
        return "System";
    case 0x09:
        return "Input";
    case 0x0C:
        if (Sub == 0x03) {
            if (Prog == 0x00) return "USB UHCI";
            if (Prog == 0x10) return "USB OHCI";
            if (Prog == 0x20) return "USB EHCI";
            if (Prog == 0x30) return "USB xHCI";
            return "USB";
        }
        if (Sub == 0x05) return "SMBus";
        return "Serial bus";
    case 0x0D:
        return "Wireless";
    default:
        return "Other";
    }
}

static void CmdHelp(int Argc, char **Argv);

static void
CmdClear(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;
    ConsoleClear();
}

static void
CmdEcho(int Argc, char **Argv)
{
    for (int i = 1; i < Argc; i++) {
        if (i > 1) {
            ConsolePutChar(' ');
        }
        ConsolePrint(Argv[i]);
    }
    ConsolePutChar('\n');
}

static void
CmdMem(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    uint64_t Free = GetFreePageCount();
    uint64_t Total = GetTotalPageCount();

    ConsolePrint("Pages free/total: ");
    ConsolePrintUInt(Free);
    ConsolePrint(" / ");
    ConsolePrintUInt(Total);
    ConsolePutChar('\n');
    ConsolePrint("Memory free/total: ");
    ConsolePrintUInt(Free / 256);
    ConsolePrint(" MB / ");
    ConsolePrintUInt(Total / 256);
    ConsolePrint(" MB\n");

    HEAP_STATS H;
    HeapGetStats(&H);

    ConsolePrint("Heap: ");
    ConsolePrintUInt(H.ArenaBytes / 1024);
    ConsolePrint(" KB in ");
    ConsolePrintUInt(H.ArenaCount);
    ConsolePrint(" arena(s), used ");
    ConsolePrintUInt(H.UsedBytes);
    ConsolePrint(" B in ");
    ConsolePrintUInt(H.UsedBlocks);
    ConsolePrint(" block(s), free ");
    ConsolePrintUInt(H.FreeBytes / 1024);
    ConsolePrint(" KB in ");
    ConsolePrintUInt(H.FreeBlocks);
    ConsolePrint(" block(s), largest free ");
    ConsolePrintUInt(H.LargestFree / 1024);
    ConsolePrint(" KB\n");
    ConsolePrint("Heap: peak ");
    ConsolePrintUInt(H.PeakUsedBytes / 1024);
    ConsolePrint(" KB, ");
    ConsolePrintUInt(H.Allocs);
    ConsolePrint(" allocs, ");
    ConsolePrintUInt(H.Frees);
    ConsolePrint(" frees, ");
    ConsolePrintUInt(H.Failures);
    ConsolePrint(" failed, ");
    ConsolePrintUInt(H.Corruptions);
    ConsolePrint(" corruption(s)\n");
}

static void PrintPadded(const char *Text, int Width);

static void
CmdModules(int Argc, char **Argv)
{
    if (!ModulesTableValid()) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No module table from the bootloader\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    if (Argc >= 2) {
        const MODULE_INFO *M = ModuleFind(Argv[1]);

        if (!M) {
            ConsoleSetAttr(CONSOLE_ATTR_ERROR);
            ConsolePrint("modules: no such module in the list\n");
            ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
            return;
        }

        ConsolePrint("name:     ");
        ConsolePrint(M->Name);
        ConsolePrint((M->Flags & MODULE_FLAG_REQUIRED) ? " (required)\n" : " (optional)\n");
        ConsolePrint("status:   ");
        ConsolePrint(ModuleStatusText(M));
        ConsolePutChar('\n');

        if (M->Status != MODULE_STATUS_OK) {
            return;
        }

        ConsolePrint("address:  0x");
        ConsolePrintHex(M->Base, 8);
        ConsolePrint("\nsize:     ");
        ConsolePrintUInt(M->Size);
        ConsolePrint(" bytes\ncrc32:    ");
        ConsolePrintHex(M->Crc32, 8);
        ConsolePrint(" (bootloader), ");
        ConsolePrintHex(M->CrcNow, 8);
        ConsolePrint(" (kernel)\n");

        uint64_t Show = M->Size < 64 ? M->Size : 64;
        const uint8_t *Data = (const uint8_t *)(uintptr_t)M->Base;

        for (uint64_t Row = 0; Row < Show; Row += 16) {
            ConsolePrintHex(Row, 4);
            ConsolePrint("  ");

            for (uint64_t i = 0; i < 16; i++) {
                if (Row + i < Show) {
                    ConsolePrintHex(Data[Row + i], 2);
                } else {
                    ConsolePrint("  ");
                }
                ConsolePutChar(' ');
            }

            ConsolePutChar(' ');

            for (uint64_t i = 0; i < 16 && Row + i < Show; i++) {
                uint8_t c = Data[Row + i];
                ConsolePutChar((c >= 32 && c < 127) ? (char)c : '.');
            }

            ConsolePutChar('\n');
        }

        return;
    }

    uint32_t Cfg = ModulesConfigStatus();

    if (Cfg != MODULE_CFG_OK) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("config: ");
        ConsolePrint(ModulesConfigText(Cfg));
        ConsolePutChar('\n');
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }

    if (ModuleCount() == 0) {
        ConsolePrint("No modules listed\n");
        return;
    }

    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    PrintPadded("name", 14);
    PrintPadded("address", 12);
    PrintPadded("size", 10);
    PrintPadded("crc32", 10);
    PrintPadded("kind", 10);
    PrintPadded("type", 9);
    ConsolePrint("status\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    for (int i = 0; i < ModuleCount(); i++) {
        const MODULE_INFO *M = ModuleAt(i);
        int Ok = ModuleUsable(M);

        PrintPadded(M->Name, 14);

        if (M->Status == MODULE_STATUS_OK) {
            ConsolePrint("0x");
            ConsolePrintHex(M->Base, 8);
            ConsolePrint("  ");
            ConsolePrintUInt(M->Size);
            for (uint64_t v = M->Size, w = 10; w > 0; w--) {
                if (v) {
                    v /= 10;
                } else {
                    ConsolePutChar(' ');
                }
            }
            ConsolePrintHex(M->Crc32, 8);
            ConsolePrint("  ");
        } else {
            ConsolePrint("-           -         -         ");
        }

        PrintPadded((M->Flags & MODULE_FLAG_REQUIRED) ? "required" : "optional", 10);

        const MOD_STATE *St = ModStateOf(i);
        const char *Type = "data";
        const char *Text = ModuleStatusText(M);

        if (Ok && St) {
            if (St->State != MOD_STATE_DATA) {
                Type = St->Kind == BLM_KIND_DRIVER ? "driver" : "program";
            }
            if (St->State != MOD_STATE_DATA) {
                Text = ModStateText(St);
            }
        }

        PrintPadded(Type, 9);

        if (!Ok || (St && (St->State == MOD_STATE_INVALID || St->State == MOD_STATE_FAILED))) {
            ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        }
        ConsolePrint(Text);
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        ConsolePutChar('\n');
    }

    ConsolePrintUInt((uint64_t)ModuleCount());
    ConsolePrint(" module(s), ");
    if (ModulesTotalBytes() < 1024) {
        ConsolePrintUInt(ModulesTotalBytes());
        ConsolePrint(" B");
    } else {
        ConsolePrintUInt(ModulesTotalBytes() / 1024);
        ConsolePrint(" KB");
    }
    ConsolePrint(" in memory, required problems ");
    ConsolePrintUInt((uint64_t)ModulesProblemCount());
    ConsolePutChar('\n');
}

static int
LooksLikePath(const char *Text)
{
    for (int i = 0; Text[i]; i++) {
        if (Text[i] == '/' || Text[i] == ':') {
            return 1;
        }
    }
    return 0;
}

static void
PrintFileModuleError(const char *Tag, int Status)
{
    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    ConsolePrint(Tag);
    ConsolePrint(": ");

    switch (Status) {
    case MODFILE_NOTFOUND: ConsolePrint("cannot open the file"); break;
    case MODFILE_NOTFILE: ConsolePrint("not a file"); break;
    case MODFILE_READ: ConsolePrint("read error"); break;
    case MODFILE_INVALID: ConsolePrint("not a valid module"); break;
    case MODFILE_WRONGKIND: ConsolePrint("wrong kind of module"); break;
    case MODFILE_MEMORY: ConsolePrint("could not load"); break;
    case MODFILE_LOADED: ConsolePrint("already loaded"); break;
    case MODFILE_STARTFAIL: ConsolePrint("the driver did not start"); break;
    default: ConsolePrint("failed"); break;
    }

    if (ModFileError()[0]) {
        ConsolePrint(" (");
        ConsolePrint(ModFileError());
        ConsolePrint(")");
    }

    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static void
CmdRun(int Argc, char **Argv)
{
    if (Argc < 2) {
        ConsolePrint("usage: run <program or path> [arguments]\n");
        return;
    }

    int Result = 0;
    int Status = LooksLikePath(Argv[1]) ? -1 : ModRunProgram(Argv[1], Argc - 1, Argv + 1, &Result);

    if (Status == 0) {
        ConsolePrint("exit code ");
        ConsolePrintUInt((uint64_t)(uint32_t)Result);
        ConsolePutChar('\n');
        return;
    }

    if (Status == -1) {
        int FileStatus = ModRunFile(Argv[1], Argc - 1, Argv + 1, &Result);

        if (FileStatus == MODFILE_OK) {
            ConsolePrint("exit code ");
            ConsolePrintUInt((uint64_t)(uint32_t)Result);
            ConsolePutChar('\n');
            return;
        }

        PrintFileModuleError("run", FileStatus);
        return;
    }

    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    if (Status == -2) {
        ConsolePrint("run: the module file is damaged, see 'modules'\n");
    } else if (Status == -3) {
        ConsolePrint("run: this module is not a program\n");
    } else {
        ConsolePrint("run: could not load the program (out of memory)\n");
    }
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static void
CmdLoad(int Argc, char **Argv)
{
    if (Argc < 2) {
        ConsolePrint("usage: load <driver file path>\n");
        return;
    }

    int Result = 0;
    int Status = ModLoadDriverFile(Argv[1], &Result);

    if (Status == MODFILE_OK) {
        ConsolePrint("driver loaded\n");
        return;
    }

    PrintFileModuleError("load", Status);
}

static void
CmdLspci(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    for (int Bus = 0; Bus < 256; Bus++) {
        for (int Dev = 0; Dev < 32; Dev++) {
            uint32_t First = PciRead((uint8_t)Bus, (uint8_t)Dev, 0, 0);

            if ((First & 0xFFFF) == 0xFFFF) {
                continue;
            }

            uint8_t Header = (uint8_t)((PciRead((uint8_t)Bus, (uint8_t)Dev, 0, 0x0C) >> 16) & 0xFF);
            int FnCount = (Header & 0x80) ? 8 : 1;

            for (int Fn = 0; Fn < FnCount; Fn++) {
                uint32_t Id = PciRead((uint8_t)Bus, (uint8_t)Dev, (uint8_t)Fn, 0);

                if ((Id & 0xFFFF) == 0xFFFF) {
                    continue;
                }

                uint32_t Class = PciRead((uint8_t)Bus, (uint8_t)Dev, (uint8_t)Fn, 0x08);

                ConsolePrintHex((uint64_t)Bus, 2);
                ConsolePutChar(':');
                ConsolePrintHex((uint64_t)Dev, 2);
                ConsolePutChar('.');
                ConsolePrintHex((uint64_t)Fn, 1);
                ConsolePrint("  ");
                ConsolePrintHex(Id & 0xFFFF, 4);
                ConsolePutChar(':');
                ConsolePrintHex(Id >> 16, 4);
                ConsolePrint("  ");
                ConsolePrint(PciClassName((uint8_t)(Class >> 24), (uint8_t)(Class >> 16), (uint8_t)(Class >> 8)));
                ConsolePutChar('\n');
            }
        }
    }
}

static void
CmdDisks(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (BlockDeviceCount() == 0) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No block devices\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    for (int i = 0; i < BlockDeviceCount(); i++) {
        ConsolePrint(BlockDeviceName(i));
        ConsolePutChar('\n');
    }
}

static void
PrintPadded(const char *Text, int Width)
{
    int Length = 0;

    while (Text[Length]) {
        ConsolePutChar(Text[Length]);
        Length++;
    }

    while (Length < Width) {
        ConsolePutChar(' ');
        Length++;
    }
}

static int
AppendUInt(char *Out, int Pos, uint64_t Value)
{
    char Digits[21];
    int N = 0;

    do {
        Digits[N++] = (char)('0' + (Value % 10));
        Value /= 10;
    } while (Value > 0);

    while (N > 0) {
        Out[Pos++] = Digits[--N];
    }

    return Pos;
}

static int
AppendText(char *Out, int Pos, const char *Text)
{
    while (*Text) {
        Out[Pos++] = *Text++;
    }
    return Pos;
}

static void
FormatSize(char *Out, uint64_t Sectors)
{
    uint64_t Bytes = Sectors * 512;
    int Pos = 0;

    if (Sectors == 0) {
        Out[0] = '-';
        Out[1] = 0;
        return;
    }

    if (Bytes >= (1ULL << 30)) {
        uint64_t Mb = Bytes >> 20;
        uint64_t Tenths = Mb * 10 / 1024;
        Pos = AppendUInt(Out, Pos, Tenths / 10);
        Out[Pos++] = '.';
        Pos = AppendUInt(Out, Pos, Tenths % 10);
        Pos = AppendText(Out, Pos, " GB");
    } else if (Bytes >= (1ULL << 20)) {
        Pos = AppendUInt(Out, Pos, Bytes >> 20);
        Pos = AppendText(Out, Pos, " MB");
    } else {
        Pos = AppendUInt(Out, Pos, Bytes >> 10);
        Pos = AppendText(Out, Pos, " KB");
    }

    Out[Pos] = 0;
}

static int
IsMounted(const char *PartName)
{
    for (int v = 0; v < FsVolumeCount(); v++) {
        if (StrEq(FsVolumeName(v), PartName)) {
            return 1;
        }
    }
    return 0;
}

static void
CmdLsblk(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (BlockDeviceCount() == 0) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No block devices\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    PrintPadded("NAME", 12);
    PrintPadded("SIZE", 11);
    PrintPadded("TABLE", 7);
    PrintPadded("TYPE", 22);
    PrintPadded("FS", 10);
    ConsolePrint("STATE\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    for (int d = 0; d < BlockDeviceCount(); d++) {
        ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
        ConsolePrint(BlockDeviceName(d));
        ConsolePutChar('\n');
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

        for (int i = 0; i < PartCount(); i++) {
            const PART_INFO *P = PartGet(i);

            if (P->Device != d) {
                continue;
            }

            char Size[24];
            FormatSize(Size, P->SectorCount);

            ConsolePrint("  ");
            PrintPadded(P->Name, 10);
            PrintPadded(Size, 11);
            PrintPadded(P->Scheme == PART_SCHEME_GPT ? "GPT" : (P->Scheme == PART_SCHEME_MBR ? "MBR" : "none"), 7);
            PrintPadded(PartTypeName(P), 22);
            PrintPadded(PartFsName(P->Fs), 10);
            ConsolePrint(IsMounted(P->Name) ? "mounted" : "-");
            ConsolePutChar('\n');
        }
    }
}

static void
PrintFsError(int Code)
{
    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    ConsolePrint(FsErrorText(Code));
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static void
PrintEntryLine(const FAT_ENTRY *E)
{
    char Flags[5];
    Flags[0] = (E->Attr & FAT_ATTR_READ_ONLY) ? 'r' : '-';
    Flags[1] = (E->Attr & FAT_ATTR_HIDDEN) ? 'h' : '-';
    Flags[2] = (E->Attr & FAT_ATTR_SYSTEM) ? 's' : '-';
    Flags[3] = ' ';
    Flags[4] = 0;
    ConsolePrint(Flags);

    if (E->Attr & FAT_ATTR_DIRECTORY) {
        ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
        PrintPadded("<DIR>", 11);
        ConsolePrint(E->Name);
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    } else {
        char Text[16];
        int Len = AppendUInt(Text, 0, E->Size);
        Text[Len] = 0;
        for (int i = Len; i < 10; i++) {
            ConsolePutChar(' ');
        }
        ConsolePrint(Text);
        ConsolePutChar(' ');
        ConsolePrint(E->Name);
    }

    ConsolePutChar('\n');
}

static int
LsCallback(const FAT_ENTRY *Entry, void *Context)
{
    (*(int *)Context)++;
    PrintEntryLine(Entry);
    return 0;
}

static void
CmdLs(int Argc, char **Argv)
{
    static FS_NODE Node;

    if (FsVolumeCount() == 0) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No FAT32 volumes mounted (see lsblk)\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    int Status = FsResolve(Argc > 1 ? Argv[1] : ".", &Node);

    if (Status != FS_OK) {
        PrintFsError(Status);
        return;
    }

    if (!Node.IsDir) {
        PrintEntryLine(&Node.Entry);
        return;
    }

    int Count = 0;
    Status = FsList(&Node, LsCallback, &Count);

    if (Status != FS_OK) {
        PrintFsError(Status);
        return;
    }

    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    ConsolePrintUInt((uint64_t)Count);
    ConsolePrint(Count == 1 ? " entry\n" : " entries\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static void
CmdPwd(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!FsHasCwd()) {
        PrintFsError(FS_ERR_NOVOLUME);
        return;
    }

    ConsolePrint(FsCwdVolume());
    ConsolePutChar(':');
    ConsolePrint(FsCwdPath());
    ConsolePutChar('\n');
}

static void
CmdCd(int Argc, char **Argv)
{
    if (Argc < 2) {
        CmdPwd(Argc, Argv);
        return;
    }

    int Status = FsChdir(Argv[1]);

    if (Status != FS_OK) {
        PrintFsError(Status);
    }
}

static int
ParseNumber(const char *Text, uint32_t *Out)
{
    uint32_t Value = 0;
    int Base = 10;

    if (Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X')) {
        Base = 16;
        Text += 2;
    }

    if (*Text == 0) {
        return 0;
    }

    while (*Text) {
        char c = *Text++;
        uint32_t Digit;

        if (c >= '0' && c <= '9') {
            Digit = (uint32_t)(c - '0');
        } else if (Base == 16 && c >= 'a' && c <= 'f') {
            Digit = (uint32_t)(c - 'a' + 10);
        } else if (Base == 16 && c >= 'A' && c <= 'F') {
            Digit = (uint32_t)(c - 'A' + 10);
        } else {
            return 0;
        }

        Value = Value * (uint32_t)Base + Digit;
    }

    *Out = Value;
    return 1;
}

static void
CmdHexdump(int Argc, char **Argv)
{
    static FS_NODE Node;
    static uint8_t Bytes[512];

    if (Argc < 2) {
        ConsolePrint("usage: hexdump <file> [offset] [length]\n");
        return;
    }

    uint32_t Offset = 0;
    uint32_t Length = 128;

    if (Argc > 2 && !ParseNumber(Argv[2], &Offset)) {
        ConsolePrint("bad offset\n");
        return;
    }

    if (Argc > 3 && !ParseNumber(Argv[3], &Length)) {
        ConsolePrint("bad length\n");
        return;
    }

    if (Length > sizeof(Bytes)) {
        Length = sizeof(Bytes);
    }

    int Status = FsResolve(Argv[1], &Node);

    if (Status != FS_OK) {
        PrintFsError(Status);
        return;
    }

    if (Node.IsDir) {
        ConsolePrint("is a directory\n");
        return;
    }

    uint32_t Got = FsRead(&Node, Offset, Bytes, Length);

    for (uint32_t i = 0; i < Got; i += 16) {
        ConsolePrintHex(Offset + i, 8);
        ConsolePrint("  ");

        for (uint32_t j = 0; j < 16; j++) {
            if (i + j < Got) {
                ConsolePrintHex(Bytes[i + j], 2);
                ConsolePutChar(' ');
            } else {
                ConsolePrint("   ");
            }
        }

        ConsolePutChar(' ');

        for (uint32_t j = 0; j < 16 && i + j < Got; j++) {
            uint8_t c = Bytes[i + j];
            ConsolePutChar((c >= 32 && c <= 126) ? (char)c : '.');
        }

        ConsolePutChar('\n');
    }

    if (Got == 0) {
        ConsolePrint("nothing to read at this offset\n");
    }
}

static void
CmdCat(int Argc, char **Argv)
{
    static FS_NODE Node;
    static uint8_t Chunk[1024];

    if (Argc < 2) {
        ConsolePrint("usage: cat <file>\n");
        return;
    }

    int Status = FsResolve(Argv[1], &Node);

    if (Status != FS_OK) {
        PrintFsError(Status);
        return;
    }

    if (Node.IsDir) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("is a directory\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    uint32_t Offset = 0;
    uint32_t Limit = 65536;

    while (Offset < Limit) {
        uint32_t Got = FsRead(&Node, Offset, Chunk, sizeof(Chunk));

        if (Got == 0) {
            break;
        }

        for (uint32_t i = 0; i < Got; i++) {
            uint8_t c = Chunk[i];

            if (c == '\n' || c == '\t') {
                ConsolePutChar((char)c);
            } else if (c >= 32 && c <= 126) {
                ConsolePutChar((char)c);
            } else if (c != '\r') {
                ConsolePutChar('.');
            }
        }

        Offset += Got;
    }

    if (Offset < Node.Entry.Size) {
        ConsoleSetAttr(CONSOLE_ATTR_DIM);
        ConsolePrint("\n[truncated at 64 KB]");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }

    ConsolePutChar('\n');
}

static void
CmdHda(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!AudioDriverLoaded()) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No sound driver is running, see the modules command\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    AudioPrintStatus();
}

static char
LowerChar(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static int
LineHasText(const char *Line, int Length, const char *Needle)
{
    int NeedleLen = 0;

    while (Needle[NeedleLen]) {
        NeedleLen++;
    }

    if (NeedleLen == 0) {
        return 1;
    }

    for (int Start = 0; Start + NeedleLen <= Length; Start++) {
        int Same = 1;

        for (int k = 0; k < NeedleLen; k++) {
            if (LowerChar(Line[Start + k]) != LowerChar(Needle[k])) {
                Same = 0;
                break;
            }
        }

        if (Same) {
            return 1;
        }
    }

    return 0;
}

static int
LineMatchesTerms(const char *Line, int Length, char **Terms, int TermCount)
{
    for (int i = 0; i < TermCount; i++) {
        if (!LineHasText(Line, Length, Terms[i])) {
            return 0;
        }
    }

    return 1;
}

static void
CmdDmesg(int Argc, char **Argv)
{
    char *Terms[8];
    int TermCount = 0;
    uint32_t Last = 0;
    int Clear = 0;

    for (int i = 1; i < Argc; i++) {
        if (StrEq(Argv[i], "-c")) {
            Clear = 1;
        } else if (StrEq(Argv[i], "-n")) {
            if (i + 1 >= Argc || !ParseNumber(Argv[i + 1], &Last) || Last == 0) {
                ConsoleSetAttr(CONSOLE_ATTR_ERROR);
                ConsolePrint("usage: dmesg [-n lines] [-c] [text ...]\n");
                ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
                return;
            }

            i++;
        } else if (TermCount < 8) {
            Terms[TermCount++] = Argv[i];
        }
    }

    const char *Text = KLogText();
    uint32_t Matching = 0;

    for (const char *P = Text; *P;) {
        const char *LineStart = P;

        while (*P && *P != '\n') {
            P++;
        }

        if (LineMatchesTerms(LineStart, (int)(P - LineStart), Terms, TermCount)) {
            Matching++;
        }

        if (*P == '\n') {
            P++;
        }
    }

    uint32_t Skip = (Last > 0 && Matching > Last) ? Matching - Last : 0;
    uint32_t Index = 0;

    ConsoleLock();

    for (const char *P = Text; *P;) {
        const char *LineStart = P;

        while (*P && *P != '\n') {
            P++;
        }

        if (LineMatchesTerms(LineStart, (int)(P - LineStart), Terms, TermCount)) {
            if (Index >= Skip) {
                for (const char *Q = LineStart; Q < P; Q++) {
                    ConsolePutChar(*Q);
                }

                ConsolePutChar('\n');
            }

            Index++;
        }

        if (*P == '\n') {
            P++;
        }
    }

    ConsoleUnlock();

    if (Clear) {
        KLogClear();
        ConsolePrint("log cleared\n");
    }
}

static void
CmdBeep(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!AudioAvailable()) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("Audio output is not available, is a sound driver loaded?\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    ConsolePrint("Playing test tone...\n");
    ConsoleFlush();
    AudioPlayTestTone();
}

static void
CmdPlay(int Argc, char **Argv)
{
    if (Argc < 2) {
        ConsolePrint("usage: play <file.wav>\n");
        return;
    }

    if (!AudioAvailable()) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("Audio output is not available, is a sound driver loaded?\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    PlayWavFile(Argv[1]);
}

static void
CmdExplorer(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    ExplorerRun();
}

static void
CmdDesktop(int Argc, char **Argv)
{
    DesktopRun(Argc >= 2 ? Argv[1] : 0);
}

static void
CmdReboot(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    ConsolePrint("Rebooting...\n");
    ConsoleFlush();
    PowerReboot();
}

static void
CmdShutdown(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    ConsolePrint("Shutting down...\n");
    ConsoleFlush();

    if (!PowerShutdown()) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("Shutdown failed: ACPI power off is not available\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }
}

static int
AppendHex4(char *Out, int Pos, uint16_t Value)
{
    for (int Shift = 12; Shift >= 0; Shift -= 4) {
        uint8_t Nib = (uint8_t)((Value >> Shift) & 0xF);
        Out[Pos++] = (char)(Nib < 10 ? '0' + Nib : 'a' + Nib - 10);
    }
    return Pos;
}

static void
CmdUsb(int Argc, char **Argv)
{
    if (Argc > 1 && StrEq(Argv[1], "list")) {
        int Shown = 0;

        for (int i = 0; i < XhciDeviceCount(); i++) {
            USB_DEVICE *D = XhciDevice(i);

            if (!D) {
                continue;
            }

            char Text[96];
            int Pos = 0;

            Pos = AppendText(Text, Pos, "port ");
            Pos = AppendUInt(Text, Pos, (uint64_t)D->Port);
            Pos = AppendText(Text, Pos, "  ");
            Pos = AppendText(Text, Pos, UsbSpeedName(D->Speed));
            Pos = AppendText(Text, Pos, "  ");
            Pos = AppendHex4(Text, Pos, D->VendorId);
            Pos = AppendText(Text, Pos, ":");
            Pos = AppendHex4(Text, Pos, D->ProductId);
            Pos = AppendText(Text, Pos, "  ");

            if (D->HubSeen) {
                Pos = AppendText(Text, Pos, "hub (unsupported)");
            } else if (D->IsMass) {
                char Names[48];
                UsbMscBlocks(D, Names, 48);
                Pos = AppendText(Text, Pos, "storage ");
                Pos = AppendText(Text, Pos, Names);
            } else {
                Pos = AppendText(Text, Pos, "other");
            }

            Text[Pos] = 0;
            ConsolePrint(Text);
            ConsolePutChar('\n');
            Shown++;
        }

        if (!Shown) {
            ConsolePrint("No USB devices enumerated. Run 'usb' to scan.\n");
        }

        return;
    }

    int New[32];
    int Removed = 0;

    ConsolePrint("Scanning USB...\n");

    int Count = UsbScan(New, 32, &Removed);

    if (Count < 0) {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("No working xHCI controller. See: dmesg XHCI\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    for (int i = 0; i < Count; i++) {
        int Index = New[i];
        int Volumes = FsMountDevice(Index);
        char Size[24];
        char Text[80];
        int Pos = 0;

        FormatSize(Size, BlockSize512(Index));

        ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
        PrintPadded(BlockDeviceName(Index), 8);
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        PrintPadded(Size, 11);

        Pos = AppendText(Text, Pos, "sector ");
        Pos = AppendUInt(Text, Pos, BlockSectorSize(Index));
        Pos = AppendText(Text, Pos, ", ");
        Pos = AppendUInt(Text, Pos, (uint64_t)Volumes);
        Pos = AppendText(Text, Pos, " volume(s) mounted\n");
        Text[Pos] = 0;
        ConsolePrint(Text);
    }

    if (Removed > 0) {
        char Text[48];
        int Pos = AppendUInt(Text, 0, (uint64_t)Removed);
        Pos = AppendText(Text, Pos, " device(s) removed\n");
        Text[Pos] = 0;
        ConsolePrint(Text);
    }

    if (Count > 0 && UsbLastScanRounds() > 1) {
        char Text[48];
        int Pos = AppendText(Text, 0, "found on attempt ");
        Pos = AppendUInt(Text, Pos, (uint64_t)UsbLastScanRounds());
        Pos = AppendText(Text, Pos, "\n");
        Text[Pos] = 0;
        ConsolePrint(Text);
    }

    if (Count == 0 && Removed == 0) {
        ConsolePrint("No new USB storage devices. See: dmesg USB\n");
    }
}

static void
PrintErrorLine(const char *Prefix, const char *Subject, const char *Text)
{
    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    ConsolePrint(Prefix);
    if (Subject) {
        ConsolePrint(": ");
        ConsolePrint(Subject);
    }
    ConsolePrint(": ");
    ConsolePrint(Text);
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static int
CwdInside(const FS_NODE *Node)
{
    if (!FsHasCwd() || !StrEq(FsCwdVolume(), FsVolumeName(Node->Volume))) {
        return 0;
    }

    const char *Cwd = FsCwdPath();
    int i = 0;

    while (Node->Path[i]) {
        if (LowerChar(Cwd[i]) != LowerChar(Node->Path[i])) {
            return 0;
        }
        i++;
    }

    return Cwd[i] == 0 || Cwd[i] == '/' || (i == 1 && Node->Path[0] == '/');
}

static int
JoinPath(char *Out, const char *Volume, const char *Dir, const char *Name)
{
    int Pos = 0;

    for (int i = 0; Volume[i] && Pos < FS_PATH_MAX - 2; i++) {
        Out[Pos++] = Volume[i];
    }

    Out[Pos++] = ':';

    for (int i = 0; Dir[i] && Pos < FS_PATH_MAX - 2; i++) {
        Out[Pos++] = Dir[i];
    }

    if (Pos > 0 && Out[Pos - 1] != '/') {
        Out[Pos++] = '/';
    }

    for (int i = 0; Name[i] && Pos < FS_PATH_MAX - 1; i++) {
        Out[Pos++] = Name[i];
    }

    Out[Pos] = 0;

    return Pos < FS_PATH_MAX - 1;
}

static void
CmdMkdir(int Argc, char **Argv)
{
    if (Argc < 2) {
        ConsolePrint("usage: mkdir <dir> [dir...]\n");
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int Status = FsCreate(Argv[i], 1, 0);

        if (Status != FS_OK) {
            PrintErrorLine("mkdir", Argv[i], FsErrorText(Status));
        }
    }
}

static void
CmdTouch(int Argc, char **Argv)
{
    static FS_NODE Node;

    if (Argc < 2) {
        ConsolePrint("usage: touch <file> [file...]\n");
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int Status = FsResolve(Argv[i], &Node);

        if (Status == FS_OK) {
            Status = FsTouch(&Node);
        } else if (Status == FS_ERR_NOTFOUND) {
            Status = FsCreate(Argv[i], 0, 0);
        }

        if (Status != FS_OK) {
            PrintErrorLine("touch", Argv[i], FsErrorText(Status));
        }
    }
}

static char TextBuffer[LINE_MAX + 2];

static const char *
TextAfterFileArgument(void)
{
    const char *p = Line;

    while (*p == ' ') {
        p++;
    }
    while (*p && *p != ' ') {
        p++;
    }
    while (*p == ' ') {
        p++;
    }

    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            p++;
        }
        if (*p) {
            p++;
        }
    } else {
        while (*p && *p != ' ') {
            p++;
        }
    }

    while (*p == ' ') {
        p++;
    }

    return p;
}

static uint32_t
BuildText(const char *Raw)
{
    int Length = 0;

    while (Raw[Length]) {
        Length++;
    }

    if (Length >= 2 && Raw[0] == '"' && Raw[Length - 1] == '"') {
        Raw++;
        Length -= 2;
    }

    uint32_t Out = 0;

    for (int i = 0; i < Length && Out < LINE_MAX; i++) {
        char c = Raw[i];

        if (c == '\\' && i + 1 < Length) {
            char Next = Raw[i + 1];

            if (Next == 'n') {
                c = '\n';
                i++;
            } else if (Next == 't') {
                c = '\t';
                i++;
            } else if (Next == '\\') {
                i++;
            }
        }

        TextBuffer[Out++] = c;
    }

    TextBuffer[Out++] = '\n';
    TextBuffer[Out] = 0;

    return Out;
}

static void
WriteText(const char *Name, int Argc, char **Argv, int Append)
{
    static FS_NODE Node;

    if (Argc < 3) {
        ConsolePrint("usage: ");
        ConsolePrint(Name);
        ConsolePrint(" <file> <text>\n");
        return;
    }

    uint32_t Length = BuildText(TextAfterFileArgument());
    int Status = FsResolve(Argv[1], &Node);

    if (Status == FS_OK) {
        if (Node.IsDir) {
            PrintErrorLine(Name, Argv[1], "is a directory");
            return;
        }

        if (!Append) {
            Status = FsTruncate(&Node, 0);
        }
    } else if (Status == FS_ERR_NOTFOUND) {
        Status = FsCreate(Argv[1], 0, &Node);
    }

    if (Status != FS_OK) {
        PrintErrorLine(Name, Argv[1], FsErrorText(Status));
        return;
    }

    uint32_t Offset = Append ? Node.Entry.Size : 0;
    uint32_t Put = FsWrite(&Node, Offset, TextBuffer, Length);

    if (Put != Length) {
        PrintErrorLine(Name, Argv[1], FsErrorText(FsLastWriteError()));
        FsSync(Node.Volume);
        return;
    }

    if (FsSync(Node.Volume) != FS_OK) {
        PrintErrorLine(Name, Argv[1], "could not flush data to the device");
        return;
    }

    ConsolePrintUInt(Length);
    ConsolePrint(Append ? " bytes appended\n" : " bytes written\n");
}

static void
CmdWrite(int Argc, char **Argv)
{
    WriteText("write", Argc, Argv, 0);
}

static void
CmdAppend(int Argc, char **Argv)
{
    WriteText("append", Argc, Argv, 1);
}

static void
CmdRm(int Argc, char **Argv)
{
    static FS_NODE Node;

    if (Argc < 2) {
        ConsolePrint("usage: rm <file> [file...]\n");
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int Status = FsResolve(Argv[i], &Node);

        if (Status != FS_OK) {
            PrintErrorLine("rm", Argv[i], FsErrorText(Status));
            continue;
        }

        if (Node.IsDir) {
            PrintErrorLine("rm", Argv[i], "is a directory, use rmdir");
            continue;
        }

        Status = FsRemove(&Node);

        if (Status != FS_OK) {
            PrintErrorLine("rm", Argv[i], FsErrorText(Status));
        }
    }
}

static void
CmdRmdir(int Argc, char **Argv)
{
    static FS_NODE Node;

    if (Argc < 2) {
        ConsolePrint("usage: rmdir <dir> [dir...]\n");
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int Status = FsResolve(Argv[i], &Node);

        if (Status != FS_OK) {
            PrintErrorLine("rmdir", Argv[i], FsErrorText(Status));
            continue;
        }

        if (!Node.IsDir) {
            PrintErrorLine("rmdir", Argv[i], "not a directory");
            continue;
        }

        if (Node.Path[0] == '/' && Node.Path[1] == 0) {
            PrintErrorLine("rmdir", Argv[i], "cannot remove a volume root");
            continue;
        }

        if (CwdInside(&Node)) {
            PrintErrorLine("rmdir", Argv[i], "cannot remove the current directory");
            continue;
        }

        Status = FsRemove(&Node);

        if (Status != FS_OK) {
            PrintErrorLine("rmdir", Argv[i], FsErrorText(Status));
        }
    }
}

static void
CmdMv(int Argc, char **Argv)
{
    static FS_NODE Src;
    static FS_NODE Dst;
    static FS_NODE Parent;
    char Name[FAT_NAME_MAX];

    if (Argc != 3) {
        ConsolePrint("usage: mv <source> <destination>\n");
        return;
    }

    int Status = FsResolve(Argv[1], &Src);

    if (Status != FS_OK) {
        PrintErrorLine("mv", Argv[1], FsErrorText(Status));
        return;
    }

    if (Src.Path[0] == '/' && Src.Path[1] == 0) {
        PrintErrorLine("mv", Argv[1], "cannot move a volume root");
        return;
    }

    if (CwdInside(&Src)) {
        PrintErrorLine("mv", Argv[1], "cannot move the current directory or its parent");
        return;
    }

    Status = FsResolve(Argv[2], &Dst);

    if (Status == FS_OK && Dst.IsDir) {
        if (FsSameNode(&Src, &Dst)) {
            PrintErrorLine("mv", Argv[2], "invalid operation");
            return;
        }

        StrCopy(Name, Src.Entry.Name);
        Parent = Dst;
    } else if (Status == FS_OK || Status == FS_ERR_NOTFOUND) {
        Status = FsResolveParent(Argv[2], &Parent, Name, FAT_NAME_MAX);

        if (Status != FS_OK) {
            PrintErrorLine("mv", Argv[2], FsErrorText(Status));
            return;
        }
    } else {
        PrintErrorLine("mv", Argv[2], FsErrorText(Status));
        return;
    }

    Status = FsRename(&Src, &Parent, Name, 0);

    if (Status != FS_OK) {
        PrintErrorLine("mv", Argv[2], FsErrorText(Status));
    }
}

typedef struct {
    FS_NODE Src;
    FS_NODE Dst;
    char Target[FS_PATH_MAX];
    uint8_t Buffer[65536];
} COPY_WORK;

static void
FormatLine(char *Out, int Max, const char *Prefix, const char *Subject, const char *Text)
{
    int Pos = 0;
    const char *Parts[5] = {Prefix, Subject ? ": " : 0, Subject, ": ", Text};

    for (int i = 0; i < 5; i++) {
        const char *P = Parts[i];

        while (P && *P && Pos < Max - 1) {
            Out[Pos++] = *P++;
        }
    }

    Out[Pos] = 0;
}

static int
CopyFileCore(const char *SrcArg, const char *DstArg, char *Msg, int Max)
{
    uint32_t Pages = (uint32_t)((sizeof(COPY_WORK) + 4095) / 4096);
    COPY_WORK *W = (COPY_WORK *)AllocPages(Pages);

    if (!W) {
        FormatLine(Msg, Max, "cp", 0, "not enough memory for the copy buffer");
        return 0;
    }

    int Ok = 0;
    int Status = FsResolve(SrcArg, &W->Src);

    if (Status != FS_OK) {
        FormatLine(Msg, Max, "cp", SrcArg, FsErrorText(Status));
        goto Done;
    }

    if (W->Src.IsDir) {
        FormatLine(Msg, Max, "cp", SrcArg, "copying directories is not supported yet");
        goto Done;
    }

    Status = FsResolve(DstArg, &W->Dst);

    if (Status == FS_OK && W->Dst.IsDir) {
        if (!JoinPath(W->Target, FsVolumeName(W->Dst.Volume), W->Dst.Path, W->Src.Entry.Name)) {
            FormatLine(Msg, Max, "cp", DstArg, "path is too long");
            goto Done;
        }

        Status = FsResolve(W->Target, &W->Dst);
    } else {
        StrCopy(W->Target, DstArg);
    }

    if (Status == FS_OK) {
        if (W->Dst.IsDir) {
            FormatLine(Msg, Max, "cp", W->Target, "is a directory");
            goto Done;
        }

        if (FsSameNode(&W->Src, &W->Dst)) {
            FormatLine(Msg, Max, "cp", W->Target, "source and destination are the same file");
            goto Done;
        }

        Status = FsTruncate(&W->Dst, 0);
    } else if (Status == FS_ERR_NOTFOUND) {
        Status = FsCreate(W->Target, 0, &W->Dst);
    }

    if (Status != FS_OK) {
        FormatLine(Msg, Max, "cp", W->Target, FsErrorText(Status));
        goto Done;
    }

    uint32_t Offset = 0;

    for (;;) {
        uint32_t Got = FsRead(&W->Src, Offset, W->Buffer, sizeof(W->Buffer));

        if (Got == 0) {
            break;
        }

        uint32_t Put = FsWrite(&W->Dst, Offset, W->Buffer, Got);

        Offset += Put;

        if (Put != Got) {
            FormatLine(Msg, Max, "cp", W->Target, FsErrorText(FsLastWriteError()));
            FsSync(W->Dst.Volume);
            goto Done;
        }
    }

    if (Offset < W->Src.Entry.Size) {
        FormatLine(Msg, Max, "cp", SrcArg, "read error, copy is incomplete");
        FsSync(W->Dst.Volume);
        goto Done;
    }

    if (FsSync(W->Dst.Volume) != FS_OK) {
        FormatLine(Msg, Max, "cp", W->Target, "could not flush data to the device");
        goto Done;
    }

    int Pos = AppendUInt(Msg, 0, Offset);
    Pos = AppendText(Msg, Pos, " bytes copied: ");
    Pos = AppendText(Msg, Pos, SrcArg);
    Msg[Pos] = 0;
    Ok = 1;

Done:
    FreePageRun(W, Pages);
    return Ok;
}

static void
PrintResult(int Ok, const char *Text)
{
    ConsoleLock();
    ConsoleSetAttr(Ok ? CONSOLE_ATTR_NORMAL : CONSOLE_ATTR_ERROR);
    ConsolePrint(Text);
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    ConsoleUnlock();
}

static int
CmdCpBg(int Argc, char **Argv, char *Msg, int Max)
{
    if (Argc != 3) {
        FormatLine(Msg, Max, "usage", 0, "cp <source file> <destination>");
        return 0;
    }

    return CopyFileCore(Argv[1], Argv[2], Msg, Max);
}

static int
ParseSigned(const char *Text, int *Out)
{
    int Negative = 0;
    uint32_t Value;

    if (*Text == '-') {
        Negative = 1;
        Text++;
    }

    if (!ParseNumber(Text, &Value)) {
        return 0;
    }

    *Out = Negative ? -(int)Value : (int)Value;
    return 1;
}

static int
CmdSpinBg(int Argc, char **Argv, char *Msg, int Max)
{
    int Seconds = 5;
    int Nice = 0;

    if (Argc > 1 && !ParseSigned(Argv[1], &Seconds)) {
        FormatLine(Msg, Max, "usage", 0, "spin [seconds] [nice]");
        return 0;
    }

    if (Argc > 2 && !ParseSigned(Argv[2], &Nice)) {
        FormatLine(Msg, Max, "usage", 0, "spin [seconds] [nice]");
        return 0;
    }

    if (Seconds < 1) {
        Seconds = 1;
    }
    if (Seconds > 600) {
        Seconds = 600;
    }

    int Self = TaskCurrentId();
    TaskSetNice(Self, Nice);

    volatile uint64_t Counter = 0;
    uint64_t End = TickCount + (uint64_t)Seconds * 1000;

    while (TickCount < End) {
        for (int i = 0; i < 1000; i++) {
            Counter++;
        }
    }

    TaskSetNice(Self, 0);

    int Pos = AppendText(Msg, 0, "spin: ");
    Pos = AppendUInt(Msg, Pos, (uint64_t)Seconds);
    Pos = AppendText(Msg, Pos, " s at nice ");

    if (Nice < 0) {
        Msg[Pos++] = '-';
        Pos = AppendUInt(Msg, Pos, (uint64_t)(-Nice));
    } else {
        Pos = AppendUInt(Msg, Pos, (uint64_t)Nice);
    }

    Pos = AppendText(Msg, Pos, ", ");
    Pos = AppendUInt(Msg, Pos, Counter / 1000000);
    Pos = AppendText(Msg, Pos, " M iterations");
    Msg[Pos] = 0;
    return 1;
}

static int
CmdSleepBg(int Argc, char **Argv, char *Msg, int Max)
{
    int Seconds = 1;

    if (Argc > 1 && !ParseSigned(Argv[1], &Seconds)) {
        FormatLine(Msg, Max, "usage", 0, "sleep <seconds>");
        return 0;
    }

    if (Seconds < 0) {
        Seconds = 0;
    }
    if (Seconds > 3600) {
        Seconds = 3600;
    }

    TaskSleep((uint32_t)Seconds * 1000);

    int Pos = AppendText(Msg, 0, "slept ");
    Pos = AppendUInt(Msg, Pos, (uint64_t)Seconds);
    Pos = AppendText(Msg, Pos, " s");
    Msg[Pos] = 0;
    return 1;
}

typedef struct {
    FS_NODE Node;
    uint8_t Buffer[65536];
} SUM_WORK;

static int
CmdSumBg(int Argc, char **Argv, char *Msg, int Max)
{
    if (Argc != 2) {
        FormatLine(Msg, Max, "usage", 0, "sum <file>");
        return 0;
    }

    uint32_t Pages = (uint32_t)((sizeof(SUM_WORK) + 4095) / 4096);
    SUM_WORK *W = (SUM_WORK *)AllocPages(Pages);

    if (!W) {
        FormatLine(Msg, Max, "sum", 0, "not enough memory for the read buffer");
        return 0;
    }

    int Ok = 0;
    int Status = FsResolve(Argv[1], &W->Node);

    if (Status != FS_OK) {
        FormatLine(Msg, Max, "sum", Argv[1], FsErrorText(Status));
        goto Done;
    }

    if (W->Node.IsDir) {
        FormatLine(Msg, Max, "sum", Argv[1], "is a directory");
        goto Done;
    }

    uint32_t Table[256];

    for (uint32_t n = 0; n < 256; n++) {
        uint32_t C = n;

        for (int k = 0; k < 8; k++) {
            C = (C >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(C & 1)));
        }

        Table[n] = C;
    }

    uint32_t Crc = 0xFFFFFFFFu;
    uint32_t Offset = 0;

    for (;;) {
        uint32_t Got = FsRead(&W->Node, Offset, W->Buffer, sizeof(W->Buffer));

        if (Got == 0) {
            break;
        }

        for (uint32_t i = 0; i < Got; i++) {
            Crc = Table[(Crc ^ W->Buffer[i]) & 0xFF] ^ (Crc >> 8);
        }

        Offset += Got;
    }

    if (Offset < W->Node.Entry.Size) {
        FormatLine(Msg, Max, "sum", Argv[1], "read error, the file is incomplete");
        goto Done;
    }

    Crc = ~Crc;

    int Pos = AppendText(Msg, 0, "crc32 ");

    for (int Shift = 28; Shift >= 0; Shift -= 4) {
        uint32_t Digit = (Crc >> Shift) & 0xF;
        Msg[Pos++] = (char)(Digit < 10 ? '0' + Digit : 'a' + Digit - 10);
    }

    Pos = AppendText(Msg, Pos, ", ");
    Pos = AppendUInt(Msg, Pos, Offset);
    Pos = AppendText(Msg, Pos, " bytes: ");
    Pos = AppendText(Msg, Pos, Argv[1]);
    Msg[Pos] = 0;
    Ok = 1;

Done:
    FreePageRun(W, Pages);
    return Ok;
}

typedef int (*BG_FN)(int Argc, char **Argv, char *Msg, int Max);

static void
RunForeground(BG_FN Fn, int Argc, char **Argv)
{
    char Msg[200];
    int Ok = Fn(Argc, Argv, Msg, (int)sizeof(Msg));

    PrintResult(Ok, Msg);
}

static void
CmdCp(int Argc, char **Argv)
{
    RunForeground(CmdCpBg, Argc, Argv);
}

static void
CmdSpin(int Argc, char **Argv)
{
    RunForeground(CmdSpinBg, Argc, Argv);
}

static void
CmdSleep(int Argc, char **Argv)
{
    RunForeground(CmdSleepBg, Argc, Argv);
}

static void
CmdSum(int Argc, char **Argv)
{
    RunForeground(CmdSumBg, Argc, Argv);
}

#define JOB_MAX 8
#define JOB_TEXT 160
#define NOTE_MAX 8
#define NOTE_LEN 120

typedef struct {
    int Used;
    int TaskId;
    int Number;
    int Argc;
    char *Argv[MAX_ARGS];
    char Text[JOB_TEXT];
    BG_FN Fn;
} JOB;

static JOB Jobs[JOB_MAX];
static int NextJobNumber = 1;
static MUTEX JobMutex;

static char Notes[NOTE_MAX][NOTE_LEN];
static int NoteHead;
static int NoteTail;
static MUTEX NoteMutex;
static int PromptLen;

static void
Notify(const char *Text)
{
    MutexLock(&NoteMutex);

    int Next = (NoteTail + 1) % NOTE_MAX;

    if (Next != NoteHead) {
        int i = 0;

        while (Text[i] && i < NOTE_LEN - 1) {
            Notes[NoteTail][i] = Text[i];
            i++;
        }

        Notes[NoteTail][i] = 0;
        NoteTail = Next;
    }

    MutexUnlock(&NoteMutex);
}

static void PrintPrompt(void);

static void
FlushNotes(void)
{
    if (NoteHead == NoteTail) {
        return;
    }

    ConsoleLock();
    ConsolePutChar('\r');

    for (int i = 0; i < PromptLen + LineLen; i++) {
        ConsolePutChar(' ');
    }

    ConsolePutChar('\r');

    for (;;) {
        char Text[NOTE_LEN];

        MutexLock(&NoteMutex);

        if (NoteHead == NoteTail) {
            MutexUnlock(&NoteMutex);
            break;
        }

        int i = 0;

        while (Notes[NoteHead][i]) {
            Text[i] = Notes[NoteHead][i];
            i++;
        }

        Text[i] = 0;
        NoteHead = (NoteHead + 1) % NOTE_MAX;
        MutexUnlock(&NoteMutex);

        ConsoleSetAttr(CONSOLE_ATTR_DIM);
        ConsolePrint(Text);
        ConsolePutChar('\n');
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }

    PrintPrompt();
    Line[LineLen] = 0;
    ConsolePrint(Line);
    ConsoleUnlock();
    ConsoleFlush();
}

static void
JobMain(void *Arg)
{
    JOB *J = (JOB *)Arg;
    char Msg[200];
    char Note[NOTE_LEN];

    int Ok = J->Fn(J->Argc, J->Argv, Msg, (int)sizeof(Msg));

    int Pos = 0;
    Note[Pos++] = '[';
    Pos = AppendUInt(Note, Pos, (uint64_t)J->Number);
    Note[Pos++] = ']';
    Note[Pos++] = ' ';

    const char *Text = Msg;

    while (*Text && Pos < NOTE_LEN - 1) {
        Note[Pos++] = *Text++;
    }

    Note[Pos] = 0;
    (void)Ok;

    Notify(Note);
    J->Used = 0;
}

static int
StartJob(BG_FN Fn, const char *Name, int Argc, char **Argv)
{
    MutexLock(&JobMutex);

    JOB *J = 0;

    for (int i = 0; i < JOB_MAX; i++) {
        if (Jobs[i].Used && !TaskExists(Jobs[i].TaskId)) {
            Jobs[i].Used = 0;
        }

        if (!Jobs[i].Used && !J) {
            J = &Jobs[i];
        }
    }

    if (!J) {
        MutexUnlock(&JobMutex);
        return -1;
    }

    int Pos = 0;

    J->Argc = Argc;

    for (int i = 0; i < Argc; i++) {
        J->Argv[i] = &J->Text[Pos];

        const char *P = Argv[i];

        while (*P && Pos < JOB_TEXT - 1) {
            J->Text[Pos++] = *P++;
        }

        J->Text[Pos++] = 0;

        if (Pos >= JOB_TEXT - 1) {
            MutexUnlock(&JobMutex);
            return -2;
        }
    }

    J->Fn = Fn;
    J->Number = NextJobNumber++;
    J->Used = 1;
    J->TaskId = -1;

    int Id = TaskCreate(Name, JobMain, J, 5, 0);

    if (Id < 0) {
        J->Used = 0;
        MutexUnlock(&JobMutex);
        return -1;
    }

    J->TaskId = Id;
    int Number = J->Number;

    MutexUnlock(&JobMutex);
    return Number * 1000 + Id;
}

static void
CmdPs(int Argc, char **Argv)
{
    static TASK_INFO List[TASK_MAX];

    (void)Argc;
    (void)Argv;

    int Count = TaskList(List, TASK_MAX);

    ConsoleLock();
    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    PrintPadded("PID", 5);
    PrintPadded("STATE", 7);
    PrintPadded("PRIO", 6);
    PrintPadded("CPU%", 7);
    PrintPadded("TIME", 9);
    PrintPadded("STACK", 7);
    PrintPadded("NAME", 12);
    ConsolePrint("WAIT\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    for (int i = 0; i < Count; i++) {
        TASK_INFO *T = &List[i];
        char Num[24];
        int Pos;

        Pos = AppendUInt(Num, 0, (uint64_t)T->Id);
        Num[Pos] = 0;
        PrintPadded(Num, 5);

        const char *State = T->State == TASK_RUNNING ? "run" :
                            T->State == TASK_READY ? "ready" :
                            T->State == TASK_SLEEPING ? "sleep" :
                            T->State == TASK_BLOCKED ? "wait" : "?";
        PrintPadded(State, 7);

        Pos = 0;

        if (T->RtPrio > 0) {
            Pos = AppendText(Num, Pos, "rt");
            Pos = AppendUInt(Num, Pos, (uint64_t)T->RtPrio);
        } else {
            Pos = AppendText(Num, Pos, "n");

            if (T->Nice < 0) {
                Num[Pos++] = '-';
                Pos = AppendUInt(Num, Pos, (uint64_t)(-T->Nice));
            } else {
                Pos = AppendUInt(Num, Pos, (uint64_t)T->Nice);
            }
        }

        Num[Pos] = 0;
        PrintPadded(Num, 6);

        Pos = AppendUInt(Num, 0, T->Permille / 10);
        Num[Pos++] = '.';
        Pos = AppendUInt(Num, Pos, T->Permille % 10);
        Num[Pos] = 0;
        PrintPadded(Num, 7);

        uint64_t Ms = T->CpuTicks;
        Pos = AppendUInt(Num, 0, Ms / 1000);
        Num[Pos++] = '.';
        Num[Pos++] = (char)('0' + (Ms % 1000) / 100);
        Num[Pos++] = 's';
        Num[Pos] = 0;
        PrintPadded(Num, 9);

        if (T->StackFreeBytes > 0) {
            Pos = AppendUInt(Num, 0, T->StackFreeBytes / 1024);
            Num[Pos++] = 'K';
            Num[Pos] = 0;
        } else {
            Pos = AppendText(Num, 0, "-");
            Num[Pos] = 0;
        }

        PrintPadded(Num, 7);
        PrintPadded(T->Name, 12);
        ConsolePrint(T->WaitReason && T->State != TASK_READY && T->State != TASK_RUNNING ? T->WaitReason : "");
        ConsolePutChar('\n');
    }

    ConsoleUnlock();
}

static void
CmdKill(int Argc, char **Argv)
{
    int Id;

    if (Argc != 2 || !ParseSigned(Argv[1], &Id)) {
        ConsolePrint("usage: kill <pid>\n");
        return;
    }

    if (TaskKill(Id)) {
        ConsolePrint("killed ");
        ConsolePrintUInt((uint64_t)Id);
        ConsolePutChar('\n');
    } else {
        PrintErrorLine("kill", Argv[1], "no such task, or it cannot be killed");
    }
}

static void
CmdNice(int Argc, char **Argv)
{
    int Id;
    int Value;

    if (Argc != 3 || !ParseSigned(Argv[1], &Id) || !ParseSigned(Argv[2], &Value)) {
        ConsolePrint("usage: nice <pid> <-20..19>\n");
        return;
    }

    if (!TaskSetNice(Id, Value)) {
        PrintErrorLine("nice", Argv[1], "no such task");
    }
}

static void
CmdRt(int Argc, char **Argv)
{
    int Id;
    int Value;

    if (Argc != 3 || !ParseSigned(Argv[1], &Id) || !ParseSigned(Argv[2], &Value)) {
        ConsolePrint("usage: rt <pid> <0..99>  (0 = normal)\n");
        return;
    }

    if (!TaskSetRealtime(Id, Value)) {
        PrintErrorLine("rt", Argv[1], "no such task");
    }
}

static uint32_t HeapTestSeed;

static uint32_t
HeapTestRandom(void)
{
    HeapTestSeed ^= HeapTestSeed << 13;
    HeapTestSeed ^= HeapTestSeed >> 17;
    HeapTestSeed ^= HeapTestSeed << 5;
    return HeapTestSeed;
}

typedef struct {
    uint8_t *Ptr;
    uint32_t Size;
    uint8_t Fill;
} HEAP_SLOT;

static int
HeapSlotValid(HEAP_SLOT *S)
{
    for (uint32_t i = 0; i < S->Size; i++) {
        if (S->Ptr[i] != (uint8_t)(S->Fill + i)) {
            return 0;
        }
    }

    return 1;
}

static void
HeapSlotFill(HEAP_SLOT *S)
{
    for (uint32_t i = 0; i < S->Size; i++) {
        S->Ptr[i] = (uint8_t)(S->Fill + i);
    }
}

static uint32_t
HeapTestSize(void)
{
    uint32_t Pick = HeapTestRandom() % 100;
    uint32_t V = HeapTestRandom();

    if (Pick < 70) {
        return 1 + V % 300;
    }

    if (Pick < 95) {
        return 300 + V % 8000;
    }

    if (Pick < 99) {
        return 8000 + V % 120000;
    }

    return 120000 + V % 400000;
}

static void
CmdHeapTest(int Argc, char **Argv)
{
    uint32_t Rounds = 20000;

    if (Argc > 1) {
        uint32_t Value = 0;

        if (!ParseNumber(Argv[1], &Value) || Value == 0 || Value > 1000000) {
            ConsoleSetAttr(CONSOLE_ATTR_ERROR);
            ConsolePrint("usage: heaptest [rounds 1-1000000]\n");
            ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
            return;
        }

        Rounds = Value;
    }

    enum { SLOTS = 192 };
    HEAP_SLOT *Slots = (HEAP_SLOT *)kzalloc(sizeof(HEAP_SLOT) * SLOTS);

    if (!Slots) {
        ConsolePrint("heaptest: not enough memory\n");
        return;
    }

    HeapTestSeed = 0x2545F491u ^ (uint32_t)TickCount;

    uint32_t Mismatch = 0;
    uint32_t Failed = 0;

    for (uint32_t Round = 0; Round < Rounds; Round++) {
        HEAP_SLOT *S = &Slots[HeapTestRandom() % SLOTS];

        if (!S->Ptr) {
            S->Size = HeapTestSize();
            S->Fill = (uint8_t)HeapTestRandom();
            S->Ptr = (uint8_t *)kmalloc(S->Size);

            if (!S->Ptr) {
                Failed++;
                continue;
            }

            HeapSlotFill(S);
            continue;
        }

        if (!HeapSlotValid(S)) {
            Mismatch++;
        }

        if (HeapTestRandom() % 3 == 0) {
            uint32_t NewSize = HeapTestSize();
            uint32_t Keep = NewSize < S->Size ? NewSize : S->Size;
            uint8_t *Moved = (uint8_t *)krealloc(S->Ptr, NewSize);

            if (!Moved) {
                Failed++;
                continue;
            }

            S->Ptr = Moved;

            for (uint32_t i = 0; i < Keep; i++) {
                if (S->Ptr[i] != (uint8_t)(S->Fill + i)) {
                    Mismatch++;
                    break;
                }
            }

            S->Size = NewSize;
            HeapSlotFill(S);
        } else {
            kfree(S->Ptr);
            S->Ptr = 0;
        }
    }

    for (int i = 0; i < SLOTS; i++) {
        if (Slots[i].Ptr) {
            if (!HeapSlotValid(&Slots[i])) {
                Mismatch++;
            }

            kfree(Slots[i].Ptr);
        }
    }

    kfree(Slots);

    uint64_t Errors = HeapCheck();
    HEAP_STATS H;
    HeapGetStats(&H);

    ConsolePrint("heaptest: ");
    ConsolePrintUInt(Rounds);
    ConsolePrint(" rounds, ");
    ConsolePrintUInt(Mismatch);
    ConsolePrint(" data mismatches, ");
    ConsolePrintUInt(Failed);
    ConsolePrint(" failed allocations, ");
    ConsolePrintUInt(Errors);
    ConsolePrint(" heap errors, ");
    ConsolePrintUInt(H.UsedBlocks);
    ConsolePrint(" blocks still in use\n");

    if (Mismatch == 0 && Errors == 0 && H.UsedBlocks == 0 && H.UsedBytes == 0) {
        ConsolePrint("heaptest: OK, peak ");
        ConsolePrintUInt(H.PeakUsedBytes / 1024);
        ConsolePrint(" KB\n");
    } else {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint("heaptest: FAILED\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }
}

static void
CmdHeapCheck(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    uint64_t Errors = HeapCheck();

    if (Errors == 0) {
        ConsolePrint("heap is consistent\n");
    } else {
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrintUInt(Errors);
        ConsolePrint(" heap error(s), see dmesg HEAP\n");
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    }
}

static void
PrintVolumeState(void)
{
    ConsolePrint("volume ");

    if (PlayerMuted() || PlayerVolume() == 0) {
        ConsolePrint("mute");
    } else {
        ConsolePrintUInt((uint64_t)PlayerVolume());
        ConsolePutChar('%');
    }

    ConsolePrint(PlayerVolumeHardware() ? " (codec)\n" : " (software)\n");
}

static void
CmdVol(int Argc, char **Argv)
{
    if (Argc > 1) {
        const char *Text = Argv[1];
        uint32_t Value = 0;

        if ((Text[0] == '+' || Text[0] == '-') && ParseNumber(Text + 1, &Value)) {
            PlayerAdjustVolume(Text[0] == '-' ? -(int)Value : (int)Value);
        } else if (ParseNumber(Text, &Value) && Value <= 100) {
            PlayerSetVolume((int)Value);
        } else {
            ConsoleSetAttr(CONSOLE_ATTR_ERROR);
            ConsolePrint("usage: vol [0-100 | +N | -N]\n");
            ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
            return;
        }
    }

    PrintVolumeState();
}

static void
CmdMute(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    PlayerToggleMute();
    PrintVolumeState();
}

static void
CmdPause(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!PlayerActive()) {
        ConsolePrint("nothing is playing\n");
        return;
    }

    if (PlayerPaused()) {
        ConsolePrint("already paused\n");
        return;
    }

    PlayerPause();
    ConsolePrint("paused, type 'resume' to continue\n");
}

static void
CmdResume(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!PlayerActive()) {
        ConsolePrint("nothing is playing\n");
        return;
    }

    if (!PlayerPaused()) {
        ConsolePrint("not paused\n");
        return;
    }

    PlayerResume();
    ConsolePrint("resumed\n");
}

static void
CmdKeyTest(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    ConsolePrint("Raw scancodes. Press keys, Fn combinations and the F row. Esc exits.\n");

    while (KeyboardGetKey() != 0) {
    }

    while (KeyboardRawGet() >= 0) {
    }

    for (;;) {
        int Byte = KeyboardRawGet();

        if (Byte < 0) {
            while (KeyboardGetKey() != 0) {
            }
            TaskSleep(10);
            continue;
        }

        if (Byte == 0x01) {
            break;
        }

        ConsoleLock();
        ConsolePrintHex((uint64_t)Byte, 2);

        if (Byte == 0xE0 || Byte == 0xE1) {
            ConsolePutChar(' ');
        } else {
            ConsolePrint((Byte & 0x80) ? "  release\n" : "  press\n");
        }

        ConsoleUnlock();
    }

    while (KeyboardGetKey() != 0) {
    }

    ConsolePrint("keytest finished\n");
}

static void
CmdStop(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (!PlayerActive()) {
        ConsolePrint("nothing is playing\n");
        return;
    }

    PlayerStop();
    ConsolePrint("stopped\n");
}

static void
PrintVolumeModes(void)
{
    if (FsVolumeCount() == 0) {
        ConsolePrint("no volumes mounted\n");
        return;
    }

    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    PrintPadded("VOLUME", 12);
    PrintPadded("FS", 8);
    PrintPadded("DEVICE", 9);
    PrintPadded("MODE", 6);
    ConsolePrint("NOTE\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    for (int v = 0; v < FsVolumeCount(); v++) {
        if (!FsVolumeOnline(v)) {
            continue;
        }

        int Protection = FsVolumeProtection(v);

        PrintPadded(FsVolumeName(v), 12);
        PrintPadded(PartFsName(FsVolumeType(v)), 8);
        PrintPadded(BlockDeviceName(FsVolumeDevice(v)), 9);

        if (FsVolumeWritable(v)) {
            ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
            PrintPadded("rw", 6);
        } else {
            PrintPadded("ro", 6);
        }

        ConsoleSetAttr(CONSOLE_ATTR_DIM);

        if (!FsVolumeSupportsWrite(v)) {
            ConsolePrint("write support not available");
        } else if (Protection == FS_PROTECT_BOOT) {
            ConsolePrint(FsProtectEnabled() ? "protected: boot volume" : "boot volume, protection is off");
        } else if (Protection == FS_PROTECT_INTERNAL) {
            ConsolePrint(FsProtectEnabled() ? "protected: internal disk" : "internal disk, protection is off");
        }

        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        ConsolePutChar('\n');
    }
}

static void
CmdRw(int Argc, char **Argv)
{
    if (Argc < 2) {
        PrintVolumeModes();
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int V = FsVolumeIndex(Argv[i]);

        if (V < 0) {
            PrintErrorLine("rw", Argv[i], "no such volume");
            continue;
        }

        int Status = FsSetWritable(V, 1);

        if (Status != FS_OK) {
            PrintErrorLine("rw", Argv[i], FsErrorText(Status));
            continue;
        }

        ConsolePrint(FsVolumeName(V));
        ConsolePrint(" is now read-write. Use ro or sync before unplugging.\n");
    }
}

static void
CmdRo(int Argc, char **Argv)
{
    if (Argc < 2) {
        for (int v = 0; v < FsVolumeCount(); v++) {
            if (FsVolumeOnline(v) && FsVolumeWritable(v)) {
                int Status = FsSetWritable(v, 0);

                if (Status != FS_OK) {
                    PrintErrorLine("ro", FsVolumeName(v), "could not flush data to the device");
                } else {
                    ConsolePrint(FsVolumeName(v));
                    ConsolePrint(" is now read-only, safe to unplug\n");
                }
            }
        }
        return;
    }

    for (int i = 1; i < Argc; i++) {
        int V = FsVolumeIndex(Argv[i]);

        if (V < 0) {
            PrintErrorLine("ro", Argv[i], "no such volume");
            continue;
        }

        int Status = FsSetWritable(V, 0);

        if (Status != FS_OK) {
            PrintErrorLine("ro", Argv[i], "could not flush data to the device");
            continue;
        }

        ConsolePrint(FsVolumeName(V));
        ConsolePrint(" is now read-only, safe to unplug\n");
    }
}

static void
CmdSync(int Argc, char **Argv)
{
    int Status = FS_OK;

    if (Argc < 2) {
        Status = FsSync(-1);
    } else {
        for (int i = 1; i < Argc; i++) {
            int V = FsVolumeIndex(Argv[i]);

            if (V < 0) {
                PrintErrorLine("sync", Argv[i], "no such volume");
                continue;
            }

            if (FsSync(V) != FS_OK) {
                Status = FS_ERR_IO;
            }
        }
    }

    if (Status != FS_OK) {
        PrintErrorLine("sync", 0, "write error while flushing");
    } else {
        ConsolePrint("synced\n");
    }
}

static void
CmdProtect(int Argc, char **Argv)
{
    if (Argc >= 2) {
        if (StrEq(Argv[1], "on")) {
            FsSetProtect(1);
        } else if (StrEq(Argv[1], "off")) {
            FsSetProtect(0);
        } else {
            ConsolePrint("usage: protect [on|off]\n");
            return;
        }
    }

    ConsolePrint("protection of boot and internal volumes: ");
    ConsoleSetAttr(FsProtectEnabled() ? CONSOLE_ATTR_ACCENT : CONSOLE_ATTR_ERROR);
    ConsolePrint(FsProtectEnabled() ? "on" : "off");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    ConsolePutChar('\n');
}

static const COMMAND Commands[] = {
    {"help",   "list commands",             CmdHelp},
    {"clear",  "clear the screen",          CmdClear},
    {"echo",   "print arguments",           CmdEcho},
    {"mem",    "show memory and heap usage", CmdMem},
    {"heaptest","stress test the kernel heap [rounds]", CmdHeapTest},
    {"heapcheck","verify kernel heap structures", CmdHeapCheck},
    {"modules","list boot modules [name]",  CmdModules},
    {"run",    "run a program module or file", CmdRun},
    {"load",   "load a driver from a file", CmdLoad},
    {"lspci",  "list PCI devices",          CmdLspci},
    {"disks",  "list block devices",        CmdDisks},
    {"lsblk",  "list disks and partitions", CmdLsblk},
    {"usb",    "scan USB storage [list]",   CmdUsb},
    {"ls",     "list directory",            CmdLs},
    {"cd",     "change directory",          CmdCd},
    {"pwd",    "print current directory",   CmdPwd},
    {"cat",    "print a text file",         CmdCat},
    {"hexdump","hex view of a file",        CmdHexdump},
    {"hda",    "show audio controller state", CmdHda},
    {"dmesg",  "show boot log [prefix]",    CmdDmesg},
    {"beep",   "play test tone",    CmdBeep},
    {"play",   "play a WAV file",           CmdPlay},
    {"mkdir",  "create a directory",        CmdMkdir},
    {"touch",  "create a file / update time", CmdTouch},
    {"write",  "write text to a file",      CmdWrite},
    {"append", "append text to a file",     CmdAppend},
    {"rm",     "delete a file",             CmdRm},
    {"rmdir",  "delete an empty directory", CmdRmdir},
    {"mv",     "move or rename",            CmdMv},
    {"cp",     "copy a file (add & for background)", CmdCp},
    {"ps",     "list tasks and CPU usage",  CmdPs},
    {"kill",   "kill a task by pid",        CmdKill},
    {"nice",   "set task priority (-20..19)", CmdNice},
    {"rt",     "set real-time priority",    CmdRt},
    {"spin",   "CPU load test [s] [nice]",  CmdSpin},
    {"sleep",  "sleep for N seconds",       CmdSleep},
    {"pause",  "pause background playback", CmdPause},
    {"resume", "resume paused playback",    CmdResume},
    {"vol",    "show or set volume [0-100|+N|-N]", CmdVol},
    {"mute",   "toggle mute",               CmdMute},
    {"keytest","show raw keyboard scancodes", CmdKeyTest},
    {"stop",   "stop background playback",  CmdStop},
    {"sum",    "CRC32 of a file (add & for background)", CmdSum},
    {"rw",     "enable writing [volume]",   CmdRw},
    {"ro",     "disable writing [volume]",  CmdRo},
    {"sync",   "flush data to devices",     CmdSync},
    {"protect","boot/internal protection [on|off]", CmdProtect},
    {"explorer","visual file explorer",     CmdExplorer},
    {"desktop","windowed desktop [file]",   CmdDesktop},
    {"reboot", "restart the machine",       CmdReboot},
    {"shutdown", "power off the machine",   CmdShutdown},
};

#define COMMAND_COUNT ((int)(sizeof(Commands) / sizeof(Commands[0])))

static void
CmdHelp(int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    for (int i = 0; i < COMMAND_COUNT; i++) {
        ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
        ConsolePrint(Commands[i].Name);
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

        int Pad = 10;
        for (const char *p = Commands[i].Name; *p; p++) {
            Pad--;
        }
        while (Pad-- > 0) {
            ConsolePutChar(' ');
        }

        ConsolePrint(Commands[i].Help);
        ConsolePutChar('\n');
    }
}

static void
Execute(void)
{
    static char Work[LINE_MAX];
    char *Argv[MAX_ARGS];
    int Argc = 0;

    StrCopy(Work, Line);

    char *p = Work;
    while (*p && Argc < MAX_ARGS) {
        while (*p == ' ') {
            *p++ = 0;
        }
        if (!*p) {
            break;
        }
        if (*p == '"') {
            p++;
            Argv[Argc++] = p;
            while (*p && *p != '"') {
                p++;
            }
            if (*p) {
                *p++ = 0;
            }
            continue;
        }
        Argv[Argc++] = p;
        while (*p && *p != ' ') {
            p++;
        }
    }

    if (Argc == 0) {
        return;
    }

    int Background = 0;

    if (Argc > 1 && StrEq(Argv[Argc - 1], "&")) {
        Background = 1;
        Argc--;
    }

    if (Background) {
        BG_FN Fn = 0;

        if (StrEq(Argv[0], "cp")) {
            Fn = CmdCpBg;
        } else if (StrEq(Argv[0], "spin")) {
            Fn = CmdSpinBg;
        } else if (StrEq(Argv[0], "sleep")) {
            Fn = CmdSleepBg;
        } else if (StrEq(Argv[0], "sum")) {
            Fn = CmdSumBg;
        }

        if (!Fn) {
            PrintErrorLine(Argv[0], 0, "cannot run in the background (use cp, sum, spin or sleep)");
            return;
        }

        int Result = StartJob(Fn, Argv[0], Argc, Argv);

        if (Result < 0) {
            PrintErrorLine(Argv[0], 0, Result == -2 ? "arguments are too long" : "no free job slot or memory");
            return;
        }

        ConsolePrint("[");
        ConsolePrintUInt((uint64_t)(Result / 1000));
        ConsolePrint("] pid ");
        ConsolePrintUInt((uint64_t)(Result % 1000));
        ConsolePutChar('\n');
        return;
    }

    for (int i = 0; i < COMMAND_COUNT; i++) {
        if (StrEq(Argv[0], Commands[i].Name)) {
            Commands[i].Fn(Argc, Argv);
            return;
        }
    }

    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    ConsolePrint("Unknown command: ");
    ConsolePrint(Argv[0]);
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

static void
PrintPrompt(void)
{
    int Len = 7;

    ConsoleLock();
    ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
    ConsolePrint("bloom");
    if (FsHasCwd()) {
        const char *V = FsCwdVolume();
        const char *P = FsCwdPath();

        ConsolePutChar(' ');
        ConsolePrint(V);
        ConsolePutChar(':');
        ConsolePrint(P);

        Len += 2;

        for (const char *q = V; *q; q++) {
            Len++;
        }
        for (const char *q = P; *q; q++) {
            Len++;
        }
    }
    ConsolePrint("> ");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    ConsoleUnlock();
    PromptLen = Len;
}

static void
HistoryAdd(void)
{
    if (LineLen == 0) {
        return;
    }

    if (HistoryCount > 0) {
        int Last = (HistoryNext + HISTORY_SIZE - 1) % HISTORY_SIZE;
        if (StrEq(History[Last], Line)) {
            return;
        }
    }

    StrCopy(History[HistoryNext], Line);
    HistoryNext = (HistoryNext + 1) % HISTORY_SIZE;

    if (HistoryCount < HISTORY_SIZE) {
        HistoryCount++;
    }
}

static void
ReplaceInput(const char *Text)
{
    while (LineLen > 0) {
        ConsolePutChar('\b');
        LineLen--;
    }

    while (*Text && LineLen < LINE_MAX - 1) {
        Line[LineLen++] = *Text;
        ConsolePutChar(*Text);
        Text++;
    }

    Line[LineLen] = 0;
}

static void
HistoryStep(int Direction)
{
    if (Direction > 0) {
        if (HistoryPos < HistoryCount) {
            HistoryPos++;
        } else {
            return;
        }
    } else {
        if (HistoryPos > 0) {
            HistoryPos--;
        } else {
            return;
        }
    }

    if (HistoryPos == 0) {
        ReplaceInput("");
        return;
    }

    int Index = (HistoryNext + HISTORY_SIZE - HistoryPos) % HISTORY_SIZE;
    ReplaceInput(History[Index]);
}

void
ShellRun(void)
{
    ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
    ConsolePrint("Bloom-OS console\n");
    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    ConsolePrint("Type 'help' for a list of commands.\n\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    PrintPrompt();
    ConsoleFlush();

    for (;;) {
        int Key = KeyboardGetKey();

        if (Key == 0) {
            if (PlayerTakeFinished()) {
                Notify("[play] finished");
            }

            char HotText[NOTE_LEN];
            uint64_t HotTick;

            while (HotplugTake(HotText, NOTE_LEN, &HotTick)) {
                Notify(HotText);
            }

            FlushNotes();

            if (ConsolePending()) {
                ConsoleFlush();
            }

            TaskSleep(4);
            continue;
        }

        if (Key == '\n') {
            ConsolePutChar('\n');
            Line[LineLen] = 0;
            HistoryAdd();
            Execute();
            LineLen = 0;
            Line[0] = 0;
            HistoryPos = 0;
            PrintPrompt();
        } else if (Key == '\b') {
            if (LineLen > 0) {
                LineLen--;
                ConsolePutChar('\b');
            }
        } else if (Key == KEY_UP) {
            HistoryStep(1);
        } else if (Key == KEY_DOWN) {
            HistoryStep(-1);
        } else if (Key >= 32 && Key <= 126) {
            if (LineLen < LINE_MAX - 1) {
                Line[LineLen++] = (char)Key;
                ConsolePutChar((char)Key);
            }
        }

        ConsoleFlush();
    }
}
