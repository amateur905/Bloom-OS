#include "kernel_api.h"

static const char *Greetings[] = { "hello", "privet", "hallo" };

int
program_main(const KERNEL_API *Api, int Argc, char **Argv)
{
    for (unsigned i = 0; i < sizeof(Greetings) / sizeof(Greetings[0]); i++) {
        Api->Print(Greetings[i]);
        Api->PrintChar(i + 1 < sizeof(Greetings) / sizeof(Greetings[0]) ? ' ' : '\n');
    }

    Api->Print("arguments: ");
    Api->PrintUInt((uint64_t)(Argc - 1));
    Api->PrintChar('\n');

    for (int i = 1; i < Argc; i++) {
        Api->Print("  ");
        Api->Print(Argv[i]);
        Api->PrintChar('\n');
    }

    return Argc - 1;
}
