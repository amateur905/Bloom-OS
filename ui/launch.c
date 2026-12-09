#include <stdint.h>
#include "launch.h"
#include "console.h"
#include "keyboard.h"
#include "modload.h"
#include "sched.h"
#include "ui.h"

static int
WaitKey(void)
{
    while (KeyboardGetKey() != 0) {
    }

    for (;;) {
        int Key = KeyboardGetKey();

        if (Key != 0) {
            return Key;
        }

        TaskSleep(5);
    }
}

static void
PrintStatus(int Status)
{
    ConsoleSetAttr(CONSOLE_ATTR_ERROR);

    switch (Status) {
    case MODFILE_NOTFOUND: ConsolePrint("Cannot open the file"); break;
    case MODFILE_NOTFILE: ConsolePrint("This is not a file"); break;
    case MODFILE_READ: ConsolePrint("Read error"); break;
    case MODFILE_INVALID: ConsolePrint("Not a valid Bloom module"); break;
    case MODFILE_WRONGKIND: ConsolePrint("Wrong kind of module"); break;
    case MODFILE_MEMORY: ConsolePrint("Could not load the module"); break;
    case MODFILE_LOADED: ConsolePrint("Already loaded"); break;
    case MODFILE_STARTFAIL: ConsolePrint("The driver did not start"); break;
    default: ConsolePrint("Failed"); break;
    }

    if (ModFileError()[0]) {
        ConsolePrint(": ");
        ConsolePrint(ModFileError());
    }

    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
}

int
LaunchModule(const char *Path, const char *Name, int IsDriver)
{
    ConsoleClear();
    ConsoleSetAttr(CONSOLE_ATTR_ACCENT);
    ConsolePrint(IsDriver ? "Driver: " : "Program: ");
    ConsolePrint(Name);
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    ConsolePrint(Path);
    ConsolePrint("\n\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);

    int Loaded = 0;

    if (IsDriver) {
        ConsolePrint("Load this driver into the running system? Press Y to load, any other key to cancel.\n");
        ConsoleFlush();

        int Key = WaitKey();

        if (Key != 'y' && Key != 'Y') {
            return 0;
        }

        int Result = 0;
        int Status = ModLoadDriverFile(Path, &Result);

        if (Status == MODFILE_OK) {
            ConsolePrint("Driver loaded.\n");
            Loaded = 1;
        } else {
            PrintStatus(Status);
        }
    } else {
        char *Argv[2];
        Argv[0] = (char *)Name;
        Argv[1] = 0;

        int Result = 0;
        int Status = ModRunFile(Path, 1, Argv, &Result);

        if (Status == MODFILE_OK) {
            ConsolePrint("\nProgram finished, exit code ");
            ConsolePrintUInt((uint64_t)(uint32_t)Result);
            ConsolePutChar('\n');
        } else {
            PrintStatus(Status);
        }
    }

    ConsoleSetAttr(CONSOLE_ATTR_DIM);
    ConsolePrint("\nPress any key to return to the explorer.\n");
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    ConsoleFlush();
    WaitKey();

    return Loaded;
}
